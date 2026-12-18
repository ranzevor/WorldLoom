# WorldLoom

**简体中文** · [English](README.en-US.md) · [构建与安装](docs/BUILD.md) · [创作指南](docs/AUTHORING.md) · [运行接口](docs/RUNTIME.md)

WorldLoom 是一个用 C++20 编写的世界构建与演化平台。你可以在浏览器里定义对象、关系和规则，观察世界随时间变化，保存修订，再把选定的开局交给玩家或 Agent。

![WorldLoom 项目封面，山谷中的河流、森林和聚落](docs/assets/cover.png)

当前为 **0.0.0 开发版**。[变更记录](CHANGELOG.md)介绍当前实现，[设计文档](docs/design/00-README.md)描述长期目标。

## 从源码打开工作台

在源码根目录执行命令。需要 CMake 3.21 及以上版本和 C++20 编译器。下列命令构建工作台宿主和配套播放器。工具链就绪后可离线构建和使用，无需模型服务、地理数据或预装作品。

### Windows

在已加载 MSVC x64 开发环境的 PowerShell 中使用 Ninja。

```powershell
$build = Join-Path ([IO.Path]::GetTempPath()) ("worldloom-" + [guid]::NewGuid())
$workspace = Join-Path $env:LOCALAPPDATA "WorldLoom\Studio"
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$build" --target worldloom_host --parallel 1
& "$build\worldloom_host.exe" --data-dir "$workspace"
```

### Linux

```sh
build="$(mktemp -d)"
workspace="${XDG_DATA_HOME:-$HOME/.local/share}/WorldLoom/Studio"
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$build" --target worldloom_host --parallel 1
"$build/worldloom_host" --data-dir "$workspace"
```

### 创建作品

1. 保持宿主运行，在浏览器打开[本机工作台](http://127.0.0.1:18090/)。在系统临时目录中打开终端提示的作者凭证文件，复制 `author_token` 的值填入「宿主访问凭证」。若启动时指定了 `--bootstrap-token-file`，使用指定文件。
2. 输入作品名称，选择「创建空白作品」。第一个对象与属性可以稍后填写。通过创作面板添加关系、计算、时间和行动，保存修订。
3. 用「试玩」体验当前开局，或通过[游玩大厅](http://127.0.0.1:18090/play/)进入已创建的运行实例。导出桌面或网页游戏的步骤见[试玩和导出](docs/AUTHORING.md#试玩和导出游戏)。

结束时在终端按 Ctrl+C。再次启动时沿用同一 `--data-dir` 即可使用已保存的工作区。工作区和凭证文件应保存在源码目录之外。

## 平台与作品

平台提供创作、计算调度、实时交互、存档与恢复。作品定义自己的规则、表现和输入方式，在定义中声明所需扩展及版本。宿主从本地目录动态加载扩展，新增作品或扩展无需重新编译平台。作品、独立扩展与数据集分别发行。

| 想做的事 | 入口 |
|---|---|
| 使用图形界面创作，管理修订与试运行 | [Studio](apps/worldloom-host/studio) · [创作指南](docs/AUTHORING.md) |
| 让 Agent 按角色协作 | [创作 MCP](docs/AUTHORING.md#工作台和外部-agent-的共同接口) · [运行与游玩](docs/RUNTIME.md) |
| 开发原生扩展或浏览器视图 | [本地工坊](docs/BUILD.md#本地扩展工坊) · [原生 SDK](src/package/include/worldloom/sdk/v1) · [视图接口](apps/worldloom-client/sdk/v1/surface.d.ts) |
| 在自己的应用中运行世界 | [CMake 接入](docs/BUILD.md#cmake-消费者) · [定义目录](docs/api/definitions.md) · [运行接口](docs/api/definition-runtime.md) · [世界包](docs/api/world-packages.md) |

### 独立扩展仓库

[construction](https://github.com/ranzevor/WorldLoom-construction) · [coordinates](https://github.com/ranzevor/WorldLoom-coordinates) · [groundcodec](https://github.com/ranzevor/WorldLoom-groundcodec) · [landform](https://github.com/ranzevor/WorldLoom-landform) · [earthfields](https://github.com/ranzevor/WorldLoom-earthfields)

## C++ 模块

安装后用 `find_package(WorldLoom CONFIG REQUIRED)` 引入，按需链接下列目标，或用 `worldloom::engine` 聚合九个模块。原生扩展使用 `worldloom::native_sdk`。

| CMake 目标 | 职责 |
|---|---|
| `worldloom::core` | 类型、身份、文件、路径和系统锁 |
| `worldloom::protocol` | 帧、CRC 与命令编解码 |
| `worldloom::kernel` | 世界状态、关系、行动、时间和历史 |
| `worldloom::driver` | 群集、浅水、野火、碰撞和导航算法 |
| `worldloom::sensory` | 可见性、声学、观察与融合 |
| `worldloom::narrative` | 动机、规划、记忆、信念与定义编译 |
| `worldloom::external` | MCP、HTTP、WebSocket、订阅与控制权交接 |
| `worldloom::package` | 定义、计算模型、依赖锁定、创作与发行 |
| `worldloom::observability` | 运行统计、审计、回放与分支辅助 |

## 参与项目

- [架构](docs/ARCHITECTURE.md) · [工程规格](engineering_specs/README.md) · [实施路线](docs/design/18-reference-implementation-roadmap.md)
- [贡献](CONTRIBUTING.md) · [支持](SUPPORT.md) · [私密安全报告](SECURITY.md) · [项目治理](docs/GOVERNANCE.md)
- [依赖](docs/DEPENDENCIES.md) · [验证](docs/VALIDATION.md) · [兼容性](docs/COMPATIBILITY.md) · [发行](docs/RELEASE.md) · [维护](MAINTENANCE.md)

## 许可

软件源码、测试、工具、构建配置和机器可读契约采用 [Apache-2.0](LICENSE)。项目原创 Markdown 和封面图采用 [CC BY 4.0](LICENSES/CC-BY-4.0.txt)，署名为 **Ranzevor**。详见[文件许可映射](LICENSES/FILE-MAP.md)、[第三方材料说明](LICENSE-NOTICE.md)、[署名通知](NOTICE)和[品牌说明](TRADEMARKS.md)。
