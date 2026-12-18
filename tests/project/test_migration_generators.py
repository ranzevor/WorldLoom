"""Migration fixture generation paths and optimized input parsing."""
from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
GENERATORS = (
    ("tests/support/generate_migration_golden.py", "--output-dir"),
    ("tests/support/generate_migration_invalid.py", "--output-dir"),
    ("tools/generate_migration_schema2_samples.py", "--output-dir"),
    ("tools/generate_migration_execution_strong_samples.py", "--output-dir"),
    ("tools/generate_migration_execution_strong_exact_samples.py", "--output-dir"),
    ("tools/generate_migration_execution_schema2_samples.py", "--output"),
    ("tools/generate_migration_execution_schema2_multi_active_samples.py", "--output"),
)


class MigrationGenerators(unittest.TestCase):
    def run_generator(self, project, name, option, output, base):
        command = [sys.executable, "-X", "utf8", "-B", str(project / name), option, str(output)]
        if name.endswith("generate_migration_invalid.py"):
            command += ["--base-dir", str(base)]
        return subprocess.run(command, cwd=project, capture_output=True, encoding="utf-8", timeout=60)

    def test_external_generation_and_output_protection(self):
        with tempfile.TemporaryDirectory(prefix="worldloom-migration-generators-") as temporary:
            parent = Path(temporary)
            project = parent / "source"
            inputs = [name for name, _ in GENERATORS] + [
                "tools/migration_schema2_fields.json",
                "tools/migration_execution_strong_fields.json",
                "tools/migration_execution_strong_exact_fields.json",
                "tools/migration_execution_schema2_multi_active_fields.json",
                "tests/support/world_migration_schema2_golden.hpp",
                "tests/support/world_migration_schema2_invalid.hpp",
                "tests/support/world_migration_execution_schema2_strong_fixed_bytes.hpp",
                "tests/support/world_migration_execution_schema2_nonempty_fixed.hpp",
            ]
            for name in inputs:
                target = project / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / name, target)
            base = parent / "generate_migration_golden"
            for name, option in GENERATORS:
                with self.subTest(generator=name):
                    output = parent / Path(name).stem
                    result = self.run_generator(project, name, option, output, base)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    headers = list(output.glob("*.hpp"))
                    self.assertTrue(headers)
                    before = {path.name: path.read_bytes() for path in headers}
                    result = self.run_generator(project, name, option, output, base)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertEqual({path.name: path.read_bytes() for path in headers}, before)
                    internal = project / "build" / ("rejected-" + Path(name).stem)
                    result = self.run_generator(project, name, option, internal, base)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertFalse(internal.exists())

    def test_reader_checks_and_cursor_reads_survive_optimization(self):
        program = """
import importlib.util, sys
spec = importlib.util.spec_from_file_location("migration_fixture", sys.argv[1])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
plan = module.conversion_plan()
raw = bytes(module.write_plan(plan).data)
if module.read_plan(raw) != plan:
    raise RuntimeError("nonempty plan roundtrip changed")
for invalid in (b"", raw[:-1]):
    try:
        module.read_plan(invalid)
    except ValueError:
        continue
    raise RuntimeError("truncated plan accepted")
"""
        for optimized in (False, True):
            with self.subTest(optimized=optimized):
                command = [sys.executable, "-X", "utf8", "-B"] + (["-O"] if optimized else [])
                result = subprocess.run(command + ["-c", program, str(ROOT / GENERATORS[0][0])],
                                        capture_output=True, encoding="utf-8", timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
