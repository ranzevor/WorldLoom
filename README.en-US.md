# WorldLoom

[简体中文](README.md) · **English** · [Build and install](docs/BUILD.md) · [Authoring](docs/AUTHORING.md) · [Runtime](docs/RUNTIME.md)

WorldLoom is a C++20 platform for creating and evolving worlds. Define objects, relationships, and rules in a browser, watch the world change over time, and save revisions. Pick a starting state for players or agents to explore.

![WorldLoom cover art depicting a river valley with forests and settlements](docs/assets/cover.png)

**0.0.0 is a development version.** The [changelog](CHANGELOG.md) describes the current implementation. The [design documents](docs/design/00-README.md) describe longer-term goals. The Studio interface and most technical documentation are in Simplified Chinese.

## Start Studio from source

Run the commands from the source root with CMake 3.21 or later and a C++20 compiler. Building the host also builds the player. With the toolchain installed, you can build and use Studio offline. No model service, geographic dataset, or preinstalled project is required.

### Windows

Use a PowerShell session configured for the MSVC x64 toolchain with Ninja available.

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

### Create a project

1. Leave the host running and open [Studio](http://127.0.0.1:18090/). Open the named author file in the system temporary directory or the new file specified by `--bootstrap-token-file`. Paste its `author_token` into **宿主访问凭证**. Use the new credential after each restart.
2. Name the project and select **创建空白作品** (create a blank project). The first object and property are optional. Add relationships, calculations, time settings, and actions, then save a revision.
3. Choose **试玩** to try the opening state, or enter an existing live instance through the [player lobby](http://127.0.0.1:18090/play/). See [game export](docs/AUTHORING.md#试玩和导出游戏) for desktop and web distribution.

Press Ctrl+C in the terminal to shut down. Reuse the same `--data-dir` to reopen the saved workspace. Keep workspaces and credentials outside the source tree.

## Platform and projects

The platform manages authoring, computation, live interactions, and persistence. A project defines its rules, presentation, and input behavior. It declares the extension versions it needs. The host loads them from a local catalog at runtime, so you can install new projects and extensions without rebuilding the platform. Projects, standalone extensions, and datasets ship separately.

| Goal | Entry points |
|---|---|
| Create projects and manage revisions | [Studio](apps/worldloom-host/studio) · [Authoring guide](docs/AUTHORING.md) |
| Connect agents by role | [Creation MCP endpoints](docs/AUTHORING.md#工作台和外部-agent-的共同接口) · [Runtime and play](docs/RUNTIME.md) |
| Build native extensions and browser views | [Local workshop](docs/BUILD.md#本地扩展工坊) · [Native SDK](src/package/include/worldloom/sdk/v1) · [View API](apps/worldloom-client/sdk/v1/surface.d.ts) |
| Embed WorldLoom in an application | [CMake integration](docs/BUILD.md#cmake-消费者) · [Definitions](docs/api/definitions.md) · [Runtime API](docs/api/definition-runtime.md) · [World packages](docs/api/world-packages.md) |

### Independent extension repositories

[construction](https://github.com/ranzevor/WorldLoom-construction) · [coordinates](https://github.com/ranzevor/WorldLoom-coordinates) · [groundcodec](https://github.com/ranzevor/WorldLoom-groundcodec) · [landform](https://github.com/ranzevor/WorldLoom-landform) · [earthfields](https://github.com/ranzevor/WorldLoom-earthfields)

## C++ modules

After installation, use `find_package(WorldLoom CONFIG REQUIRED)` to link individual targets or `worldloom::engine` for all nine modules. Native extensions link to `worldloom::native_sdk`.

| CMake target | Responsibility |
|---|---|
| `worldloom::core` | Types, identity, paths, files, and locks |
| `worldloom::protocol` | Framing, CRC, and command codecs |
| `worldloom::kernel` | World state, relationships, actions, time, and history |
| `worldloom::driver` | Flocking, shallow water, wildfire, collision, and navigation |
| `worldloom::sensory` | Visibility, acoustics, observation, and fusion |
| `worldloom::narrative` | Motivation, planning, memory, beliefs, and definition compilation |
| `worldloom::external` | MCP, HTTP, WebSocket, subscriptions, and control handoff |
| `worldloom::package` | Definitions, models, dependency locking, authoring, and distribution |
| `worldloom::observability` | Metrics, audit, replay, and branch tools |

## Contributing

- [Architecture](docs/ARCHITECTURE.md) · [Engineering specifications](engineering_specs/README.md) · [Roadmap](docs/design/18-reference-implementation-roadmap.md)
- [Contributing](CONTRIBUTING.md) · [Support](SUPPORT.md) · [Private security reports](SECURITY.md) · [Governance](docs/GOVERNANCE.md)
- [Dependencies](docs/DEPENDENCIES.md) · [Validation](docs/VALIDATION.md) · [Compatibility](docs/COMPATIBILITY.md) · [Releases](docs/RELEASE.md) · [Maintenance](MAINTENANCE.md)

## License

Software, tests, tools, build configuration, and machine-readable contracts use [Apache-2.0](LICENSE). Original Markdown and the cover artwork use [CC BY 4.0](LICENSES/CC-BY-4.0.txt), attributed to **Ranzevor**. See the [file license map](LICENSES/FILE-MAP.md), [third-party materials](LICENSE-NOTICE.md), [notices](NOTICE), and [trademark policy](TRADEMARKS.md).
