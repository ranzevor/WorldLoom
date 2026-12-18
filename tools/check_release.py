"""Build, test, install, and run WorldLoom consumers on the current host."""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def resolve_tool(value: str | None, fallback: str) -> Path:
    candidate = value or shutil.which(fallback)
    if not candidate:
        raise ValueError(f"required tool unavailable: {fallback}")
    path = Path(candidate).resolve()
    if not path.is_file():
        raise ValueError(f"required tool unavailable: {candidate}")
    return path


def run_step(name: str, argv: list[str], cwd: Path,
             timeout: int, environment: dict[str, str]) -> bool:
    try:
        process = subprocess.run(
            argv, cwd=cwd, env=environment, capture_output=True,
            timeout=timeout, check=False,
        )
    except subprocess.TimeoutExpired:
        print(f"{name}: timed out after {timeout} seconds", file=sys.stderr)
        return False
    except OSError as error:
        print(f"{name}: {error}", file=sys.stderr)
        return False
    if process.returncode:
        sys.stderr.buffer.write(process.stdout + process.stderr)
        print(f"{name}: exit {process.returncode}", file=sys.stderr)
        return False
    return True


def installed_artifact_errors(source: Path, prefix: Path,
                              install_manifest: Path | None = None) -> list[str]:
    errors: list[str] = []
    prefix = prefix.resolve()
    manifest = install_manifest or (prefix.parent / "build/install_manifest.txt")
    expected_files: set[str] = set()
    manifest_valid = True
    try:
        manifest_rows = manifest.read_text(encoding="utf-8").splitlines()
    except OSError as error:
        errors.append("fresh install manifest unavailable: " + str(error))
        manifest_valid = False
        manifest_rows = []
    if not manifest_rows:
        errors.append("fresh install manifest is empty")
        manifest_valid = False
    for row in manifest_rows:
        path = Path(row)
        if not path.is_absolute():
            path = prefix / path
        try:
            name = path.resolve().relative_to(prefix).as_posix()
        except ValueError:
            errors.append("fresh install manifest path escapes prefix: " + row)
            manifest_valid = False
            continue
        if name in expected_files:
            errors.append("fresh install manifest contains duplicate artifact: " + name)
            manifest_valid = False
        expected_files.add(name)

    actual_files = {
        path.resolve().relative_to(prefix).as_posix()
        for path in prefix.rglob("*")
        if path.is_file() and not path.is_symlink()
    }

    suffix = ".exe" if os.name == "nt" else ""
    required = [
        prefix / "bin" / f"worldloom_host{suffix}",
        prefix / "bin" / f"worldloom_game{suffix}",
        prefix / "share/WorldLoom/LICENSE",
        prefix / "share/WorldLoom/NOTICE",
        prefix / "share/WorldLoom/LICENSE-NOTICE.md",
        prefix / "share/WorldLoom/TRADEMARKS.md",
        prefix / "share/WorldLoom/LICENSES/CC-BY-4.0.txt",
        prefix / "share/WorldLoom/LICENSES/FILE-MAP.md",
    ]
    assets = prefix / "share/WorldLoom"
    required.append(assets / "workshop" / "server.py")
    for root, destination in ((source / "apps/worldloom-host/studio", assets / "studio"),
                              (source / "apps/worldloom-client", assets / "client")):
        required.extend(destination / path.relative_to(root)
                        for path in sorted(root.rglob("*")) if path.is_file() and not path.is_symlink())
    for name in ("WorldLoomConfig.cmake", "WorldLoomConfigVersion.cmake", "WorldLoomTargets.cmake",
                 "WorldLoomNative.cmake", "AssembleExtension.cmake", "PackResources.py"):
        matches = list(prefix.glob(f"lib*/cmake/WorldLoom/{name}"))
        if len(matches) != 1:
            errors.append("installed CMake package file missing or duplicated: " + name)
        else:
            required.append(matches[0])
    for config_targets in sorted(prefix.glob("lib*/cmake/WorldLoom/WorldLoomTargets-*.cmake")):
        required.append(config_targets)

    static_modules = ("core", "kernel", "driver", "sensory", "narrative", "external", "package")
    for module in static_modules:
        archive_name = f"worldloom_{module}.lib" if os.name == "nt" else f"libworldloom_{module}.a"
        matches = list(prefix.glob(f"lib*/{archive_name}"))
        if len(matches) != 1:
            errors.append("installed static library missing or duplicated: " + archive_name)
        else:
            required.append(matches[0])

    modules = ("core", "protocol", "kernel", "driver", "sensory", "narrative", "external", "package", "observability")
    source_headers = {
        path.relative_to(source / "src" / module / "include").as_posix()
        for module in modules
        for path in (source / "src" / module / "include").rglob("*.hpp")
    }
    installed_headers = {
        path.relative_to(prefix / "include").as_posix()
        for path in (prefix / "include").rglob("*.hpp")
    }
    if source_headers != installed_headers:
        errors.append("installed public-header inventory differs from source")
    else:
        for name in sorted(source_headers):
            source_path = next(
                path for module in modules
                for path in (source / "src" / module / "include").rglob("*.hpp")
                if path.relative_to(source / "src" / module / "include").as_posix() == name
            )
            if source_path.read_bytes() != (prefix / "include" / name).read_bytes():
                errors.append("installed public header differs from source: " + name)

    allowed_files = {
        path.relative_to(prefix).as_posix()
        for path in required
        if path.is_relative_to(prefix)
    }
    allowed_files.update("include/" + name for name in source_headers)
    if manifest_valid:
        for name in sorted(allowed_files - expected_files):
            errors.append("fresh install manifest artifact missing: " + name)
        for name in sorted(expected_files - allowed_files):
            errors.append("fresh install manifest contains unexpected artifact: " + name)
    for name in sorted(allowed_files - actual_files):
        errors.append("expected installed artifact missing: " + name)
    for name in sorted(actual_files - allowed_files):
        errors.append("unexpected installed regular artifact: " + name)
        if name not in expected_files:
            errors.append("installed artifact absent from fresh install manifest: " + name)

    for path in required:
        if not path.is_file() or path.is_symlink() or path.stat().st_size == 0:
            errors.append("invalid installed artifact: " + path.relative_to(prefix).as_posix())
    for path in prefix.rglob("*"):
        if path.is_symlink():
            errors.append("installed artifact symlink is not allowed: " + path.relative_to(prefix).as_posix())
        elif not path.is_dir() and not path.is_file():
            errors.append("installed artifact is not regular: " + path.relative_to(prefix).as_posix())
    return errors


def source_include_errors(source: Path, build: Path, prefix: Path) -> list[str]:
    errors: list[str] = []
    cache = build / "CMakeCache.txt"
    try:
        cache_text = cache.read_text(encoding="utf-8")
    except OSError as error:
        return ["installed consumer CMake cache missing: " + str(error)]
    if "WORLDLOOM_USE_INSTALLED:BOOL=ON" not in cache_text:
        errors.append("installed consumer mode was not enabled")
    package_line = next(
        (line for line in cache_text.splitlines() if line.startswith("WorldLoom_DIR:PATH=")), "",
    )
    package_value = package_line.partition("=")[2]
    if (not package_value
            or not Path(package_value).resolve().is_relative_to(prefix.resolve())):
        errors.append("installed consumer resolved WorldLoom outside the install prefix")

    database = build / "compile_commands.json"
    include_root = str((source / "src").resolve())
    metadata_found = False
    if database.is_file():
        try:
            rows = json.loads(database.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            errors.append("installed consumer compile database invalid: " + str(error))
        else:
            if not isinstance(rows, list) or not rows:
                errors.append("installed consumer compile database contains no compile commands")
            else:
                usable_database_row = False
                for index, row in enumerate(rows):
                    if not isinstance(row, dict):
                        errors.append(
                            f"installed consumer compile database row {index} is not an object"
                        )
                        continue
                    command = row.get("command")
                    arguments = row.get("arguments")
                    valid_command = isinstance(command, str) and bool(command.strip())
                    valid_arguments = (
                        isinstance(arguments, list)
                        and bool(arguments)
                        and all(isinstance(value, str) and bool(value.strip()) for value in arguments)
                    )
                    if not valid_command and not valid_arguments:
                        errors.append(
                            f"installed consumer compile database row {index} has no usable command"
                        )
                        continue
                    usable_database_row = True
                    if ((valid_command and include_root in command)
                            or (valid_arguments and any(include_root in value for value in arguments))):
                        errors.append("installed consumer borrowed source include paths")
                metadata_found = usable_database_row
    metadata_paths = {
        path
        for pattern in ("*.vcxproj", "*.props", "*.rsp", "flags.make")
        for path in build.rglob(pattern)
    }
    for path in sorted(metadata_paths):
        try:
            text = path.read_text(encoding="utf-8", errors="ignore")
            if not text.strip():
                errors.append("installed consumer build metadata is empty: " + str(path))
            else:
                metadata_found = True
            if include_root in text:
                errors.append("installed consumer borrowed source include paths")
                return errors
        except OSError as error:
            errors.append("installed consumer build metadata unreadable: " + str(error))
            return errors
    if not metadata_found:
        errors.append("installed consumer compilation metadata unavailable")
    return errors


def ctest_command(ctest: Path, build: Path, *, multi: bool,
                  parallel: int | None = None) -> list[str]:
    command = [
        str(ctest), "--test-dir", str(build), "--output-on-failure", "--no-tests=error",
    ]
    if parallel is not None:
        command += ["--parallel", str(parallel)]
    if multi:
        command += ["-C", "Release"]
    return command


def execute(root: Path = ROOT, work_root: Path | None = None, *,
            cmake: str | None = None, ctest: str | None = None,
            cxx: str | None = None,
            parallel: int = 1) -> list[str]:
    root = Path(root).resolve()
    errors: list[str] = []
    if parallel < 1:
        return ["parallelism must be positive"]
    try:
        cmake_path = resolve_tool(cmake, "cmake")
        if ctest:
            ctest_path = resolve_tool(ctest, "ctest")
        else:
            sibling = cmake_path.with_name("ctest" + (".exe" if os.name == "nt" else ""))
            ctest_path = sibling if sibling.is_file() else resolve_tool(None, "ctest")
        cxx_path = resolve_tool(cxx, "cl" if os.name == "nt" else "c++")
    except ValueError as error:
        return [str(error)]

    if work_root is None:
        parent = Path(tempfile.gettempdir()).resolve()
        if parent.is_relative_to(root):
            return ["temporary work directory must be outside the source tree"]
        work = Path(tempfile.mkdtemp(prefix="worldloom-release-", dir=parent))
    else:
        work = Path(work_root).resolve()
        if work.exists():
            return ["release work root must not already exist"]
        if work.is_relative_to(root):
            return ["release work root must be outside the source tree"]
        work.mkdir(parents=True)
    try:
        build = work / "build"
        install = work / "install"
        header_build = work / "header-self-contained"
        header_consumer = work / "header-consumer"
        module_consumer = work / "module-consumer"
        environment = os.environ.copy()
        environment["PYTHONDONTWRITEBYTECODE"] = "1"
        warning_flag = "/WX" if os.name == "nt" else "-Werror"
        environment["CXXFLAGS"] = " ".join(filter(None, (environment.get("CXXFLAGS", ""), warning_flag)))
        tool_directories = [str(path.parent) for path in (cmake_path, ctest_path, cxx_path)]
        environment["PATH"] = os.pathsep.join(dict.fromkeys(
            tool_directories + [environment.get("PATH", "")],
        ))

        def step(name: str, argv: list[str], cwd: Path = root, timeout: int = 1800) -> bool:
            if not run_step(name, argv, cwd, timeout, environment):
                errors.append("installation check failed: " + name)
                return False
            return True

        python = str(Path(sys.executable).resolve())
        multi = os.name == "nt" and "ninja" not in environment.get("CMAKE_GENERATOR", "").lower()
        msvc_embedded = (
            ["-DCMAKE_POLICY_DEFAULT_CMP0141=NEW", "-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded"]
            if os.name == "nt" and not multi
            else []
        )
        configure = [
            str(cmake_path), "-S", str(root), "-B", str(build),
            "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_CXX_COMPILER={cxx_path}",
            *msvc_embedded,
            "-DBUILD_TESTING=ON",
            "-DWORLDLOOM_ENABLE_ALLOCATION_SCANS=OFF", "-DWORLDLOOM_ENABLE_EXTENDED_TESTS=OFF",
            "-DWORLDLOOM_ENFORCE_PERFORMANCE=OFF", "-DWORLDLOOM_ENABLE_SANITIZERS=OFF",
            f"-DCMAKE_INSTALL_PREFIX={install}",
        ]
        if not errors:
            step("configure", configure)
        build_command = [str(cmake_path), "--build", str(build), "--parallel", str(parallel)]
        if multi:
            build_command += ["--config", "Release"]
        if not errors:
            step("build", build_command, timeout=3600)
        test_command = ctest_command(ctest_path, build, multi=multi, parallel=1)
        if not errors:
            step("ctest", test_command, timeout=3600)

        header_configure = [
            str(cmake_path), "-S", str(root / "tests/build/header-self-contained"),
            "-B", str(header_build), "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_CXX_COMPILER={cxx_path}",
            *msvc_embedded,
        ]
        if not errors:
            step("public-header-configure", header_configure)
        header_build_command = [str(cmake_path), "--build", str(header_build), "--parallel", str(parallel)]
        if multi:
            header_build_command += ["--config", "Release"]
        if not errors:
            step("public-header-build", header_build_command, timeout=3600)

        install_command = [str(cmake_path), "--install", str(build), "--prefix", str(install)]
        if multi:
            install_command += ["--config", "Release"]
        if not errors:
            step("install", install_command)
        if not errors:
            artifact_errors = installed_artifact_errors(root, install, build / "install_manifest.txt")
            errors.extend("installation check failed: " + error for error in artifact_errors)
        if not errors:
            relocated = work / "relocated-install"
            install.rename(relocated)
            install = relocated

        suffix = ".exe" if os.name == "nt" else ""
        installed_commands = [
            ("installed-host-help", [str(install / "bin" / f"worldloom_host{suffix}"), "--help"]),
            ("installed-host-once-check", [str(install / "bin" / f"worldloom_host{suffix}"),
                                           "--auto-instantiate-packages", "--port", "0", "--once-check"]),
        ]
        if not errors:
            for name, argv in installed_commands:
                if not step(name, argv, cwd=work, timeout=60):
                    break

        for label, source_dir, consumer_build in (
            ("header-consumer", root / "tests/build/header-consumer", header_consumer),
            ("module-consumer", root / "tests/build/module-consumer", module_consumer),
        ):
            if errors:
                break
            consumer_configure = [
                str(cmake_path), "-S", str(source_dir), "-B", str(consumer_build),
                "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_CXX_COMPILER={cxx_path}",
                *msvc_embedded,
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                "-DWORLDLOOM_USE_INSTALLED=ON", f"-DCMAKE_PREFIX_PATH={install}",
            ]
            if not step(label + "-configure", consumer_configure):
                break
            consumer_build_command = [
                str(cmake_path), "--build", str(consumer_build), "--parallel", str(parallel),
            ]
            if multi:
                consumer_build_command += ["--config", "Release"]
            if not step(label + "-build", consumer_build_command, timeout=3600):
                break
            include_errors = source_include_errors(root, consumer_build, install)
            errors.extend("installation check failed: " + error for error in include_errors)
            if errors:
                break
            consumer_test = ctest_command(ctest_path, consumer_build, multi=multi)
            if not step(label + "-ctest", consumer_test, timeout=1800):
                break

        return errors
    finally:
        if work.exists():
            shutil.rmtree(work)



def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--work-root", type=Path, help="项目外部尚不存在的临时目录")
    parser.add_argument("--cmake")
    parser.add_argument("--ctest")
    parser.add_argument("--cxx")
    parser.add_argument("--parallel", type=int, default=1)
    args = parser.parse_args()
    errors = execute(args.root, args.work_root, cmake=args.cmake, ctest=args.ctest,
                     cxx=args.cxx, parallel=args.parallel)
    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        return 1
    print("Build, test, install, and consumer checks passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
