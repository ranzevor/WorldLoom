# 构建、安装与模块接入

[运行工作台](../README.md#从源码打开工作台) · [使用 C++ SDK](#cmake-消费者) · [开发扩展](#本地扩展工坊) · [工程检查](VALIDATION.md)

核心库使用 C++20、系统线程、文件与动态装载接口。平台构建需要 CMake 3.21 或更高版本。下面在 Windows 使用已配置 MSVC x64 的开发终端和 Ninja，在 Linux 使用支持 C++20 的编译器与系统默认生成器。Python、Ninja 和 Zig 在不同任务中的用途见[依赖说明](DEPENDENCIES.md)。

## 外部构建目录

从源码根目录开始。构建目录用于中间文件和可执行程序，安装前缀用于部署，工作区用于保存创作内容。三个目录可以独立选择。以下命令使用外部目录，构建发行配置的正式程序。

### Windows

```powershell
$build = Join-Path ([IO.Path]::GetTempPath()) ("worldloom-" + [guid]::NewGuid())
$prefix = Join-Path $env:LOCALAPPDATA "WorldLoom\Install"
$workspace = Join-Path $env:LOCALAPPDATA "WorldLoom\Studio"
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$build" --config Release --parallel 1
cmake --install "$build" --config Release --prefix "$prefix"
```

### Linux

```sh
build="$(mktemp -d)"
prefix="$HOME/.local/WorldLoom"
workspace="${XDG_DATA_HOME:-$HOME/.local/share}/WorldLoom/Studio"
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$build" --config Release --parallel 1
cmake --install "$build" --config Release --prefix "$prefix"
```

若只需要在源码目录中使用工作台，构建时可指定 `--target worldloom_host` 并省略安装。多配置生成器使用 `--config Release`，输出通常位于构建目录的 `Release/` 子目录。

## 构建选项

| 选项 | 默认 | 用途 |
|---|---|---|
| `BUILD_TESTING` | ON | 构建默认功能测试，需要 Python 3.10 及以上版本 |
| `WORLDLOOM_ENABLE_ALLOCATION_SCANS` | OFF | 分配及故障扫描 |
| `WORLDLOOM_ENABLE_EXTENDED_TESTS` | OFF | 诊断程序、大网格及长期负载 |
| `WORLDLOOM_ENFORCE_PERFORMANCE` | OFF | 专用环境中的耗时阈值 |
| `WORLDLOOM_ENABLE_SANITIZERS` | OFF | GNU/Clang ASan 与 UBSan |

开启测试时 CMake 要求构建目录位于项目外。默认测试保留断言并使用独立工作目录。启动参数和各类检查见[验证指南](VALIDATION.md)。

## 构建工作台和独立游戏

`worldloom_host` 包含 Studio、创作 MCP、作品修订和管理接口。构建它时会同时构建 `worldloom_game`。两者共享 `worldloom_runtime` 的运行、参与、同步和保存逻辑。仅需播放器时指定 `--target worldloom_game`。

安装后，可在源码目录外启动工作台。以下命令明确选择安装前缀内的静态资源，即使当前目录也有源码，也能使用同一套安装文件。

```powershell
& "$prefix\bin\worldloom_host.exe" --data-dir "$workspace" --studio-root "$prefix\share\WorldLoom\studio" --client-root "$prefix\share\WorldLoom\client"
```

```sh
"$prefix/bin/worldloom_host" --data-dir "$workspace" \
  --studio-root "$prefix/share/WorldLoom/studio" --client-root "$prefix/share/WorldLoom/client"
```

| 参数 | 作用 |
|---|---|
| `--host`、`--port` | 默认监听 `127.0.0.1:18090`。端口 `0` 由系统分配，访问启动输出中的地址。 |
| `--data-dir` | 存放工作台、身份、运行世界、资源与存档。使用同一目录恢复已有工作区。 |
| `--bootstrap-token-file` | 将作者凭证写入指定的新文件，未指定时使用系统临时目录。用 `author_token` 登录。 |
| `--role-token-file <角色> <文件>` | 单独指定 `agent`、`reviewer` 或 `observer` 的新文件，每个角色使用不同路径。 |
| `--packages-dir` | 指定纯数据世界包目录。自动实例化另需 `--auto-instantiate-packages`。 |
| `--extensions-dir` | 选择本地原生扩展目录，默认在可执行程序旁的 `extensions/`。 |
| `--game-runtime`、`--alternate-game-runtime`、`--web-runtime` | 分别选择游戏运行程序、另一系统的运行程序及网页游戏的附加运行程序。可选目标见[试玩和导出](AUTHORING.md#试玩和导出游戏)。 |

## 安装与搬移

| 安装位置 | 内容 |
|---|---|
| `bin/` | `worldloom_host` 和 `worldloom_game` |
| `include/worldloom/` | 模块公开头文件与扩展服务表 |
| `<libdir>/` | 模块静态库 |
| `<libdir>/cmake/WorldLoom/` | CMake 包、导出目标、扩展组装与资源打包工具 |
| `share/WorldLoom/` | `studio/`、`client/`、`workshop/` 以及许可和署名材料 |

`<libdir>` 由 CMake 的 `GNUInstallDirs` 决定。搬移时保留这些目录之间的相对关系。安装前缀与工作区、纯数据包和扩展目录分别管理。

## CMake 消费者

在使用方项目中用 `find_package` 导入已安装目标。已有目标 `my_app` 只需要链接实际使用的模块。

```cmake
find_package(WorldLoom 0.0 CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE worldloom::kernel worldloom::package)
```

配置使用方项目时传入 `-DCMAKE_PREFIX_PATH=<安装前缀>`。`worldloom::core`、`kernel`、`driver`、`sensory`、`narrative`、`external`、`package` 为静态库。`worldloom::protocol`、`worldloom::observability` 和聚合目标 `worldloom::engine` 为接口目标。公开名称与文件格式见[兼容说明](COMPATIBILITY.md)。

## 本地扩展工坊

[工坊](../apps/worldloom-workshop/server.py)是本机 stdio MCP 服务。它在指定目录编辑扩展源码、组装资源并调用本机编译器。宿主的[创作 MCP](AUTHORING.md#工作台和外部-agent-的共同接口)负责作品定义、版本和成员授权。两个入口可由不同角色使用。

配置 MCP 客户端时将 Python 设为命令，将 `-B`、脚本路径及下表各参数分别作为参数传入。源码版脚本为 `apps/worldloom-workshop/server.py`，安装版为 `share/WorldLoom/workshop/server.py`。工坊通过标准输入接收 JSON-RPC 消息，每行一条。

| 参数 | 作用 |
|---|---|
| `--role` | `extension` 编辑扩展，`data` 处理资源，`visual` 和 `interaction` 编辑客户端，`build` 负责编译，`release` 负责安装与退役，`director` 具有上述全部工坊能力。 |
| `--workspace` | 扩展源码的父目录，每个扩展位于以自身标识命名的子目录中。 |
| `--build` | 存放独立扩展构建目录。编译、安装和退役时需要。使用源码版时可指向已有的平台构建目录以便读取 `sdk/`。 |
| `--sdk` | 直接指定含 `WorldLoomConfig.cmake` 的目录。也可使用 `WorldLoom_DIR` 或由安装版工坊定位同一前缀的 SDK。 |
| `--catalog` | 扩展安装目录。与宿主的 `--extensions-dir` 指向同一处。安装版默认使用安装前缀的 `bin/extensions/`。 |
| `--project`、`--packages` | 退役时分别提供使用该目录的工作区及世界包根目录，可重复指定。 |

扩展工程使用 `find_package(WorldLoom CONFIG REQUIRED)` 和 [`worldloom_native_extension`](../cmake/WorldLoomNative.cmake)。`MANIFEST` 指向 `extension.json`，`RUNTIME` 指定运行代码。按需声明 `STUDIO`、`COMMON`、`CLIENT`、`EDITOR`、`API`、`RESOURCES` 和 `WASM`。先安装 `requires` 中声明的依赖，再构建依赖方。原生模块与宿主使用相容的 [SDK ABI](COMPATIBILITY.md#宿主与扩展)。

通过 `tools/list` 获取当前角色的工具。`worldloom_extension_build` 构建当前源码版本，`worldloom_extension_install` 将其安装到本地目录。作品引用确切版本后，宿主按需装载。工坊的退役操作依据配置的工作区、包和已安装扩展判断引用关系。

启动凭证每次启动更新，文件在正常退出时清理。使用 `--stdio-mcp --auth-stdin` 时通过私有输入管道的首行提供凭证，随后才传入 JSON-RPC。不要在命令行传递令牌。
