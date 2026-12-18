"""Package the WorldLoom platform sources and selected independent extensions."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import stat
import zipfile


ROOT = Path(__file__).resolve().parents[1]

# The notice files accompany each independently distributable source tree.
LEGAL = (
    "LICENSE", "LICENSE-NOTICE.md", "NOTICE", "TRADEMARKS.md",
    "LICENSES/FILE-MAP.md", "LICENSES/CC-BY-4.0.txt",
)

def source_path(root: Path, relative: str) -> Path:
    path = root
    for part in relative.split("/"):
        if (not part or part in (".", "..") or ":" in part or "\\" in part
                or part.endswith((" ", ".")) or any(ord(c) < 32 for c in part)):
            raise ValueError("Invalid release path")
        path = path / part
        info = path.lstat()
        if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
            raise ValueError("Linked release input")
    if not stat.S_ISREG(info.st_mode):
        raise ValueError("Expected a regular file")
    return path


def public_paths(root: Path, name: str):
    seen = {name.casefold()}
    yield name
    for entry in source_path(root, name).read_text(encoding="utf-8").splitlines():
        if not entry or entry.startswith("#"):
            continue
        if entry.casefold() in seen:
            raise ValueError("Duplicate release path")
        seen.add(entry.casefold())
        yield entry


def platform_sources():
    for name in public_paths(ROOT, "tools/source-files.txt"):
        yield "platform/" + name, source_path(ROOT, name)


def extension_sources(directory: Path, selected: list[str]):
    if not selected:
        return
    if directory.is_symlink() or getattr(directory.lstat(), "st_file_attributes", 0) & 0x400:
        raise ValueError("Linked extension workspace")
    directory = directory.resolve(strict=True)
    for module in sorted(set(selected)):
        if not re.fullmatch(r"[a-z][a-z0-9_.-]{0,95}", module) or ".." in module or module.endswith("."):
            raise ValueError("Expected an extension directory name")
        manifest = source_path(directory, module + "/extension.json")
        identity = json.loads(manifest.read_text(encoding="utf-8-sig"))
        if (identity.get("schema") != "worldloom.extension/1" or identity.get("id") != module
                or "platform" in identity or "resources" in identity):
            raise ValueError("Expected a source manifest")
        for name in public_paths(directory / module, "source-files.txt"):
            parts = {p.casefold() for p in name.split("/")}
            if parts.intersection({"data", "resources", "drafts", "worlds", "saves", "hosted_worlds"}):
                raise ValueError("External inputs cannot be published")
            if name not in (*LEGAL, ".gitignore", ".gitattributes", "extension.json", "CMakeLists.txt", "source-files.txt") and not name.endswith(
                    (".cpp", ".hpp", ".h", ".js", ".css", ".html", ".ts", ".cmake", ".inc", ".md")):
                raise ValueError("Unsupported extension source type")
            path = module + "/" + name
            yield "extensions/" + path, source_path(directory, path)


def package(output: Path, directory: Path, selected: list[str]) -> None:
    if output.suffix.lower() != ".zip":
        raise ValueError("Choose a new .zip file")
    destination = output.parent.resolve(strict=True) / output.name
    if destination.is_relative_to(ROOT) and destination.parent != ROOT / "dist":
        raise ValueError("Use dist/ or a directory outside the source tree")
    if selected and destination.is_relative_to(directory.resolve()):
        raise ValueError("Keep the ZIP outside the extension workspace")
    entries = [*platform_sources(), *extension_sources(directory, selected)]
    project = source_path(ROOT, "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"^project\(WorldLoom VERSION (\d+\.\d+\.\d+)\b", project, re.MULTILINE)
    if not version:
        raise ValueError("Missing WorldLoom source version")
    base = f"WorldLoom-{version[1]}-source"
    with destination.open("xb") as stream:
        try:
            with zipfile.ZipFile(stream, "w") as archive:
                for name, path in entries:
                    if not stat.S_ISREG(path.lstat().st_mode):
                        raise ValueError(f"Expected regular file: {name}")
                    # Fixed metadata keeps workstation names, mtimes and ACLs out of the ZIP.
                    entry = zipfile.ZipInfo(f"{base}/{name}")
                    entry.create_system = 3
                    entry.external_attr = (stat.S_IFREG | 0o644) << 16
                    entry.compress_type = zipfile.ZIP_DEFLATED
                    with path.open("rb") as source, archive.open(entry, "w") as target:
                        shutil.copyfileobj(source, target, length=256 * 1024)
            stream.flush()
        except BaseException:
            stream.close()
            destination.unlink(missing_ok=True)
            raise
    print(f"{output.name} ({len(entries)} files, {len(set(selected))} extensions)")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="New ZIP path in an existing directory")
    parser.add_argument("--extensions-dir", type=Path, default=ROOT / "extensions",
                        help="Directory containing the separately maintained extension sources")
    parser.add_argument("--extension", action="append", default=[], metavar="ID",
                        help="Include this extension source. Repeat for each selected ID.")
    options = parser.parse_args()
    try:
        package(options.output, options.extensions_dir, options.extension)
    except (ValueError, OSError, zipfile.LargeZipFile) as issue:
        parser.error(str(issue))


if __name__ == "__main__":
    main()
