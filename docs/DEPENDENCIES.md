# 依赖与工具

## 运行时

- C++20 标准库、线程库和系统动态装载接口。
- Windows 或 POSIX 的文件、目录、锁与同步接口，Windows 套接字使用 `ws2_32`。
- Studio 与玩家页使用浏览器原生 HTML、CSS 和 JavaScript 模块。平台源码已包含前端资源。

核心库通过 CMake 模块目标声明依赖，运行时不下载第三方包。作品在定义中选择原生扩展版本，扩展通过 `requires` 声明直接依赖。宿主按平台和版本从本地目录解析。模型提供者使用的执行环境与资源由其实际契约声明。

## 构建与检查

- CMake 3.21+。
- 支持 C++20 的 MSVC、GNU 或 Clang 工具链。
- Python 3.10+ 用于本地工坊、资源打包、源码分发、模式、生成器和工程检查。平台以 `BUILD_TESTING=OFF` 构建时不要求运行 Python。
- Ninja 用于工坊构建和首页的 Windows 命令。手动配置工程时可使用匹配工具链的其他生成器。
- 指定 `WASM` 的扩展使用 Zig 的 `c++` 驱动生成浏览器计算模块。可通过 `WORLDLOOM_WASM_COMPILER` 指定可执行程序。只构建平台时无需 Zig。
- 原生模块使用与宿主兼容的 SDK、目标架构、标准库与运行库。接口见[兼容说明](COMPATIBILITY.md#宿主与扩展)。

GitHub Actions 工作流按完整 Git commit 固定执行版本：

| Action | 对应版本 | 固定提交 |
|---|---|---|
| `actions/checkout` | `v7.0.1` | `3d3c42e5aac5ba805825da76410c181273ba90b1` |
| `actions/setup-python` | `v7.0.0` | `5fda3b95a4ea91299a34e894583c3862153e4b97` |

升级时核对发行版本、对应提交、权限变化和实际工作流。`.github/workflows/source.yml` 检查模式、生成器与工程入口，`.github/workflows/functional.yml` 执行 Windows/Linux 构建与 CTest。

## 第三方资料

文档引用 C++、CMake、Python、SemVer、OpenUSD、W3C、Ink、OpenGL/WebGL 与研究资料作为技术标准或比较背景。引用不引入其源码。独立扩展的外部资源由扩展说明列出，平台源码包不携带这些数据。升级依赖时核对源兼容、ABI 与布局、文件格式、线程、资源预算、消费者和许可证影响。
