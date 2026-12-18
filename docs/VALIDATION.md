# 验证指南

按当前改动的影响选择检查对象与配置。已通过且未受影响的检查沿用原结果，新增能力及实际受影响的分支取得对应证据。测试工作目录位于项目外部。

## 工程契约

```sh
PYTHONDONTWRITEBYTECODE=1 python3 tests/project/test_definition_schemas.py
PYTHONDONTWRITEBYTECODE=1 python3 tests/project/test_migration_generators.py
PYTHONDONTWRITEBYTECODE=1 python3 tests/project/test_delivery.py
```

## 构建与功能测试

```sh
worldloom_build="$(mktemp -d)"
cmake -S . -B "$worldloom_build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DWORLDLOOM_ENABLE_ALLOCATION_SCANS=OFF \
  -DWORLDLOOM_ENABLE_EXTENDED_TESTS=OFF \
  -DWORLDLOOM_ENFORCE_PERFORMANCE=OFF
cmake --build "$worldloom_build" --parallel 1
ctest --test-dir "$worldloom_build" --output-on-failure --parallel 1
```

Windows 多配置构建增加 `--config Release`，CTest 增加 `-C Release`。默认测试保留断言，各程序使用独立工作目录；同一构建目录和配置只运行一套 CTest。

游戏交付涉及[创作 MCP 与下载接口](AUTHORING.md#试玩和导出游戏)。相关集成客户端使用 `worldloom_authoring_compose`、`worldloom_authoring_release` 和 `worldloom_authoring_delivery`，并区分草稿修订、发行与运行实例。

| 独立入口 | 所需输入 |
|---|---|
| `python -B tests/project/reference_game_packages.py <宿主路径>` | 配套的宿主和播放器，覆盖桌面与网页游戏的分块导出和保存 |
| `python -B tests/project/reference_computations.py <宿主路径> <扩展目录>` | 含球面计算提供者的本地扩展目录。省略目录时使用宿主的默认目录 |
| `node tests/project/reference_blueprint_play.mjs <宿主路径>` | 宿主以及支持 ES 模块和内置 Fetch 的 Node.js |
| `node tests/project/reference_computation_editor.mjs` | 可直接导入客户端 ES 模块的 Node.js |

公开头可使用 `python3 tools/check_public_headers.py` 做逐头 C++20 语法检查。模块消费者分别取得其声明模块的传递依赖，避免聚合路径掩盖依赖问题。

## 安装与冷恢复

安装检查通过移动后的前缀核对安装清单、模块库、公开头、客户端资源、扩展工具链和 CMake 配置。各模块和聚合目标分别使用安装前缀中的接口。

受影响的恢复检查覆盖完整定义及确切模型、SCALAR 和 RELATIONS 格式、保存与独立进程恢复、进行中行动及预约、回执、关系来源、失败保护和版本缺失。包安装、引用及卸载核对索引替换前后的实际状态。

`python -B tools/check_release.py` 提供本机完整工程检查；其通过结果仅对应实际执行的构建、测试、安装和消费者。

## 分配、性能与故障专项

分配扫描、ASan/UBSan、长期性能、大网格、介质错误及崩溃恢复使用独立构建，开始前固定输入、线程、资源预算、超时和停止条件。默认单工作线程；超时、崩溃与中断记录实际结果。故障检查包含失败分支、合法邻例及原输出保护。

## 阶段与产品验收

`python -B tools/check_delivery.py` 在内存中关联设计、交付、来源及已有证据。`--require-milestone` 选择交付配置中声明的里程碑。

平台检查覆盖创作、扩展、运行、保存、恢复与分发。应用按自己的定义、依赖和运行配置确定负载。
