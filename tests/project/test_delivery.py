import copy
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


SOURCE = Path(__file__).resolve().parents[2] / "tools/check_delivery.py"
SPEC = importlib.util.spec_from_file_location("check_delivery", SOURCE)
delivery = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(delivery)


class DeliveryContract(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        (self.root / "docs/design").mkdir(parents=True)
        self.design = self.root / "docs/design/01-vision.md"
        self.design.write_text(
            "# Vision\n\n**DS3-CORE-01 · Declared behavior.** Required behavior.\n\n"
            "```text\n**DS3-CORE-99 · Example.**\n```\n\n"
            "### EX-CREATE-01 · Scenario\n\nCheck the observable result.\n", encoding="utf-8")
        self.source = self.root / "src/engine/include/engine.hpp"
        self.source.parent.mkdir(parents=True)
        self.source.write_text("#pragma once\n", encoding="utf-8")
        self.plan = {
            "release": "0.1.0", "milestones": [{"id": "M1", "requires": []}],
            "document_areas": {"01": "definitions"}, "scenario_areas": {"CREATE": "definitions"},
            "areas": {"definitions": {
                "milestone": "M1", "owner": "platform", "entrypoints": ["src/engine/include/engine.hpp"],
                "acceptance": "Check the observable result.", "implementation_state": "partial",
                "scenario_groups": ["EX-CREATE"]}},
            "acceptance_records": {}, "delivery_records": {}, "reference_catalogs": [], "delivery_specification": "delivery.json"}
        self.specification = {
            "schema": "worldloom.delivery-specification/1",
            "deliverables": {"M1.definitions": {
                "milestone": "M1", "description": "Definition contracts", "dependencies": [],
                "entrypoints": ["src/engine/include/engine.hpp"], "acceptance": "Check definition contracts."}},
            "requirements": {
                identifier: {"final_milestone": "M1", "deliverables": ["M1.definitions"],
                             "scenarios": ["EX-CREATE-01"], "implementation_state": "partial"}
                for identifier in ("DS3-CORE-01", "EX-CREATE-01")},
            "delivery_records": {},
        }
        self.save_specification()

    def save_specification(self):
        (self.root / "delivery.json").write_text(json.dumps(self.specification), encoding="utf-8")

    def test_declared_scope_and_pending_acceptance(self):
        index = delivery.build_index(self.root, self.plan)
        self.assertEqual([item["id"] for item in index["requirements"]], ["DS3-CORE-01", "EX-CREATE-01"])
        self.assertTrue(all(item["acceptance_state"] == "pending" for item in index["requirements"]))
        self.assertEqual(index["requirements"][0]["scenarios"], ["EX-CREATE-01"])

    def test_contract_only_area_does_not_claim_an_implementation(self):
        contract = self.root / "contract.schema.json"
        contract.write_text('{"type":"object"}', encoding="utf-8")
        area = self.plan["areas"]["definitions"]
        area["entrypoints"] = []
        area["contract_entrypoints"] = ["contract.schema.json"]
        item = self.specification["deliverables"]["M1.definitions"]
        item["entrypoints"] = []
        item["contract_entrypoints"] = ["contract.schema.json"]
        for mapping in self.specification["requirements"].values():
            mapping["implementation_state"] = "planned"
        self.save_specification()
        index = delivery.build_index(self.root, self.plan)
        for record in index["requirements"]:
            self.assertEqual(record["entrypoints"], [])
            self.assertEqual(record["contract_entrypoints"], ["contract.schema.json"])
            self.assertEqual(record["implementation_state"], "planned")
            self.assertEqual(record["acceptance_state"], "pending")
        contract.unlink()
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)

    def test_area_without_contract_or_implementation_is_rejected(self):
        self.plan["areas"]["definitions"]["entrypoints"] = []
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)

    def test_missing_mapping_and_duplicate_identifiers(self):
        self.specification["requirements"]["DS3-CORE-01"]["scenarios"] = []
        self.save_specification()
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)
        self.design.write_text(self.design.read_text(encoding="utf-8") +
                               "\n**DS3-CORE-01 · Duplicate.**\n", encoding="utf-8")
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)

    def test_acceptance_requires_current_evidence(self):
        record = delivery.build_index(self.root, self.plan)["requirements"][0]
        with self.assertRaises(ValueError):
            delivery.check_acceptance(self.root, record, {"state": "accepted"})
        evidence = self.root / "result.json"
        evidence.write_text(json.dumps({"result": "passed"}), encoding="utf-8")
        claim = {"state": "verified", "requirement_content_id": record["content_id"],
                 "verified_scope": "Declared behavior", "evidence": [
                     {"path": "result.json", "content_id": delivery.digest(evidence.read_bytes())}],
                 "source_identities": [{"path": "src/engine/include/engine.hpp",
                                        "content_id": delivery.digest(self.source.read_bytes())}]}
        delivery.check_acceptance(self.root, record, claim)
        with self.assertRaises(ValueError):
            delivery.check_acceptance(self.root, record, dict(claim, state="accepted"))
        self.source.write_text("changed\n", encoding="utf-8")
        with self.assertRaises(ValueError):
            delivery.check_acceptance(self.root, record, claim)

    def test_document_change_updates_index_and_paths_are_scoped(self):
        before = delivery.build_index(self.root, self.plan)
        self.design.write_text(self.design.read_text(encoding="utf-8").replace(
            "Required behavior.", "Changed behavior."), encoding="utf-8")
        after = delivery.build_index(self.root, self.plan)
        self.assertNotEqual(before["documents"], after["documents"])
        self.assertNotEqual(before["requirements"][0]["content_id"], after["requirements"][0]["content_id"])
        with self.assertRaises(ValueError):
            delivery.scoped_path(self.root, "../outside")

    def test_failed_publication_preserves_old_index(self):
        output = self.root / "index.json"
        output.write_text("old", encoding="utf-8")
        with patch.object(delivery.os, "replace", side_effect=OSError("replace failed")):
            with self.assertRaises(OSError):
                delivery.atomic_write(output, "new")
        self.assertEqual(output.read_text(encoding="utf-8"), "old")
        self.assertEqual(sorted(path.name for path in self.root.iterdir()), ["delivery.json", "docs", "index.json", "src"])

    def test_reference_catalog_is_locked_to_exact_content(self):
        catalog = self.root / "catalog.json"
        catalog.write_text(json.dumps({"source": {"version": "1"}, "summary": {}, "coverage": {}}), encoding="utf-8")
        self.plan["reference_catalogs"] = [{"id": "reference", "path": "catalog.json", "version": "1",
                                              "content_id": delivery.digest(catalog.read_bytes())}]
        self.assertEqual(delivery.inspect_catalogs(self.root, self.plan, True)[0]["availability"], "present")
        catalog.write_text(json.dumps({"source": {"version": "2"}, "summary": {}, "coverage": {}}), encoding="utf-8")
        with self.assertRaises(ValueError):
            delivery.inspect_catalogs(self.root, self.plan, True)
        catalog.unlink()
        self.assertEqual(delivery.inspect_catalogs(self.root, self.plan, False)[0]["availability"], "unavailable")
        with self.assertRaises(ValueError):
            delivery.inspect_catalogs(self.root, self.plan, True)

    def test_claim_cannot_refer_to_an_undeclared_requirement(self):
        self.plan["acceptance_records"]["DS3-CORE-99"] = {"state": "partial"}
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)

    def test_behavior_catalog_tracks_its_exact_source(self):
        source = self.root / "catalog.json"
        source.write_text(json.dumps({"source": {"version": "1"}, "summary": {}, "coverage": {}}), encoding="utf-8")
        source_id = delivery.digest(source.read_bytes())
        behavior = self.root / "behaviors.json"
        behavior.write_text(json.dumps({"game": "reference", "version": "1", "source_catalog_content_id": source_id,
                                        "summary": {"observed": 0}, "open_behavior_families": ["runtime"]}), encoding="utf-8")
        self.plan["reference_catalogs"] = [{"id": "reference", "path": "catalog.json", "version": "1", "content_id": source_id,
                                          "behavior_catalog": {"path": "behaviors.json", "content_id": delivery.digest(behavior.read_bytes())}}]
        result = delivery.inspect_catalogs(self.root, self.plan, True)[0]
        self.assertEqual(result["behavior_catalog"]["summary"]["observed"], 0)
        behavior.write_text("{}", encoding="utf-8")
        with self.assertRaises(ValueError):
            delivery.inspect_catalogs(self.root, self.plan, True)

    def test_stage_gate_keeps_later_full_acceptance_pending(self):
        self.plan["milestones"].append({"id": "M4", "requires": ["M1"]})
        for mapping in self.specification["requirements"].values():
            mapping["final_milestone"] = "M4"
        self.save_specification()
        index = delivery.build_index(self.root, self.plan)
        item = index["deliverables"][0]
        evidence = self.root / "result.json"
        evidence.write_text('{"result":"passed"}', encoding="utf-8")
        self.plan["delivery_records"][item["id"]] = {
            "state": "verified", "deliverable_content_id": item["content_id"],
            "verified_scope": "Definition contracts", "evidence": [
                {"path": "result.json", "content_id": delivery.digest(evidence.read_bytes())}],
            "source_identities": [{"path": "src/engine/include/engine.hpp",
                                   "content_id": delivery.digest(self.source.read_bytes())}],
        }
        self.save_specification()
        index = delivery.build_index(self.root, self.plan)
        self.assertTrue(delivery.milestone_readiness(index, "M1", self.plan)["ready"])
        self.assertFalse(delivery.milestone_readiness(index, "M4", self.plan)["ready"])
        self.assertTrue(all(item["acceptance_state"] == "pending" for item in index["requirements"]))
        self.source.write_text("changed", encoding="utf-8")
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)

    def test_delivery_mapping_is_complete_and_dependencies_are_acyclic(self):
        original = copy.deepcopy(self.specification)
        del self.specification["requirements"]["DS3-CORE-01"]
        self.save_specification()
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)
        self.specification = copy.deepcopy(original)
        self.specification["deliverables"]["M1.definitions"]["dependencies"] = ["M1.definitions"]
        self.save_specification()
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)
        self.specification = original
        self.plan["milestones"].append({"id": "M0", "requires": []})
        self.specification["requirements"]["DS3-CORE-01"]["final_milestone"] = "M0"
        self.save_specification()
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)

    def test_release_requires_author_acceptance(self):
        self.plan["milestones"].append({"id": "M9", "requires": ["M1"]})
        self.assertIn("author-product-acceptance", delivery.milestone_readiness(
            delivery.build_index(self.root, self.plan), "M9", self.plan)["pending"])
        self.plan["release_acceptance"] = {"state": "accepted"}
        with self.assertRaises(ValueError):
            delivery.build_index(self.root, self.plan)

    def test_release_requires_passed_performance_and_stability(self):
        index = {"deliverables": [{"id": "M9.release", "milestone": "M9", "state": "verified"}],
                 "requirements": [{"id": "DS3-REF-05", "final_milestone": "M9", "acceptance_state": "verified"}]}
        self.plan["release_acceptance"] = {"state": "accepted"}
        for state in [None, "pending", "failed", "passed"]:
            with self.subTest(state=state):
                if state is not None:
                    self.plan["performance"] = {"measurement_state": state}
                result = delivery.milestone_readiness(index, "M9", self.plan)
                self.assertEqual(result["ready"], state == "passed")
                self.assertEqual(result["pending"], [] if state == "passed" else ["performance-and-stability"])
                self.assertTrue(delivery.milestone_readiness(index, "M8", self.plan)["ready"])


if __name__ == "__main__":
    unittest.main()
