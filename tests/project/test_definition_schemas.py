import json
from pathlib import Path
import re
import unittest
from urllib.parse import urldefrag


ROOT = Path(__file__).resolve().parents[2]
SOURCES = (
    "src/narrative/include/worldloom/narrative/field_class.hpp",
    "src/narrative/include/worldloom/narrative/field_class_defaults.hpp",
    "src/narrative/include/worldloom/narrative/class_definition.hpp",
    "src/narrative/include/worldloom/narrative/class_operation.hpp",
    "src/package/include/worldloom/package/capability_contract.hpp",
    "src/package/include/worldloom/package/definition_runtime.hpp",
)


def schemas():
    documents = {}
    for source in SOURCES:
        content = (ROOT / source).read_text(encoding="utf-8")
        for raw in re.findall(r'R"json\((.*?)\)json"', content, re.DOTALL):
            document = json.loads(raw)
            identifier = document["$id"]
            if identifier in documents:
                raise ValueError("duplicate schema " + identifier)
            documents[identifier] = document
    return documents


def references(value):
    if isinstance(value, dict):
        if "$ref" in value:
            yield value["$ref"]
        for child in value.values():
            yield from references(child)
    elif isinstance(value, list):
        for child in value:
            yield from references(child)


class DefinitionSchemas(unittest.TestCase):
    def test_all_published_schema_documents_parse(self):
        documents = schemas()
        self.assertEqual(len(documents), 11)
        self.assertIn("urn:worldloom:field-class:2", documents)
        self.assertIn("urn:worldloom:class-definition:3", documents)
        self.assertIn("urn:worldloom:capability-contract:1", documents)
        self.assertIn("urn:worldloom:capability-mapping:1", documents)
        self.assertIn("urn:worldloom:native-relations-world:2", documents)
        self.assertIn("urn:worldloom:native-relations-world:3", documents)
        for identifier, document in documents.items():
            with self.subTest(schema=identifier):
                self.assertEqual(document["type"], "object")
                self.assertEqual(document["$schema"], "https://json-schema.org/draft/2020-12/schema")
                self.assertTrue(set(document["required"]).issubset(document["properties"]))

    def test_all_local_and_imported_references_resolve(self):
        documents = schemas()
        for identifier, document in documents.items():
            for reference in references(document):
                with self.subTest(schema=identifier, reference=reference):
                    target, fragment = urldefrag(reference)
                    resolved = documents[target or identifier]
                    if fragment:
                        self.assertTrue(fragment.startswith("/"))
                        for segment in fragment[1:].split("/"):
                            resolved = resolved[segment.replace("~1", "/").replace("~0", "~")]
                    self.assertIsInstance(resolved, dict)

    def test_common_schema_v1_header_matches_spec_exactly(self):
        spec_path = ROOT / "engineering_specs/02_architecture_and_icd/schemas/worldloom-common-v1.schema.json"
        source_path = ROOT / "src/core/src/common_schema_v1_data.cpp"
        spec_bytes = spec_path.read_bytes()
        source_text = source_path.read_text(encoding="utf-8")
        raw_hex = re.findall(r"0x([0-9a-fA-F]{2})u", source_text)
        embedded_bytes = bytes(int(h, 16) for h in raw_hex)
        self.assertEqual(embedded_bytes, spec_bytes)

        common_doc = json.loads(spec_bytes.decode("utf-8"))
        self.assertEqual(common_doc["$schema"], "https://json-schema.org/draft/2020-12/schema")
        self.assertEqual(len(common_doc["$defs"]), 71)
        for reference in references(common_doc):
            self.assertTrue(reference.startswith("#/"))
            resolved = common_doc
            for segment in reference[2:].split("/"):
                resolved = resolved[segment.replace("~1", "/").replace("~0", "~")]
            self.assertIsInstance(resolved, dict)


if __name__ == "__main__":
    unittest.main()
