"""Check public CMake options across fresh and existing configurations."""
from pathlib import Path
import argparse
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
OPTIONS = (
    "ENFORCE_PERFORMANCE",
    "ENABLE_ALLOCATION_SCANS",
    "ENABLE_EXTENDED_TESTS",
    "ENABLE_SANITIZERS",
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cmake", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="worldloom-options-") as directory:
        root = Path(directory)
        source = root / "source"
        source.mkdir()
        script = [
            "cmake_minimum_required(VERSION 3.21)",
            "project(WorldLoomOptionConsumer LANGUAGES NONE)",
            f'include("{(ROOT / "cmake/WorldLoomOptions.cmake").as_posix()}")',
        ]
        for name in OPTIONS:
            script.append(f'worldloom_option({name} "{name}" OFF)')
        script.append('file(WRITE "${CMAKE_BINARY_DIR}/value.txt" "${WORLDLOOM_ENFORCE_PERFORMANCE}")')
        configuration = "\n".join(script) + "\n"
        project = source / "CMakeLists.txt"
        project.write_text(configuration, encoding="utf-8")

        def configure(name, values, expected):
            build = root / name
            result = subprocess.run(
                [args.cmake, "-S", str(source), "-B", str(build), *values],
                capture_output=True, text=True, timeout=45,
            )
            assert result.returncode == 0, result.stdout + result.stderr
            assert (build / "value.txt").read_text(encoding="utf-8") == expected
            cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
            for option in OPTIONS:
                current = next(line for line in cache.splitlines() if line.startswith(f"WORLDLOOM_{option}:BOOL="))
                assert current.split("=", 1)[1] in ("ON", "OFF", "TRUE", "FALSE", "YES", "NO")

        configure("defaults", [], "OFF")
        configure("public-off", ["-DWORLDLOOM_ENFORCE_PERFORMANCE=OFF"], "OFF")
        configure("public-on", ["-DWORLDLOOM_ENFORCE_PERFORMANCE=YES"], "YES")
        configure("public-off", ["-DWORLDLOOM_ENFORCE_PERFORMANCE=ON"], "ON")
        configure("public-off", ["-DWORLDLOOM_ENFORCE_PERFORMANCE=OFF"], "OFF")
        configure("all-public", [f"-DWORLDLOOM_{option}=ON" for option in OPTIONS], "ON")
        configure("all-public", [f"-DWORLDLOOM_{option}=OFF" for option in OPTIONS], "OFF")
        project.write_text(
            'cmake_minimum_required(VERSION 3.21)\n'
            'project(PreviousOptionConsumer LANGUAGES NONE)\n'
            'option(WORLDLOOM_ENFORCE_PERFORMANCE "Previous performance option" ON)\n',
            encoding="utf-8",
        )
        previous = subprocess.run(
            [args.cmake, "-S", str(source), "-B", str(root / "upgrade")],
            capture_output=True, text=True, timeout=45,
        )
        assert previous.returncode == 0, previous.stdout + previous.stderr
        project.write_text(configuration, encoding="utf-8")
        configure("upgrade", ["-DWORLDLOOM_ENFORCE_PERFORMANCE=OFF"], "OFF")
    print("build_option_configurations=8 failures=0")


if __name__ == "__main__":
    main()
