"""Index WorldLoom design contracts and check their delivery evidence."""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
PLAN_PATH = Path("engineering_specs/10_qa_and_conformance/delivery-plan.json")
CLAUSE = re.compile(r"^\*\*(DS3-[A-Z]+-\d+)\s*[·.]\s*(.+?)\*\*(.*)$")
NAMED_HEADING = re.compile(r"^#{2,6}\s+((?:DS3-DEC|EX-[A-Z]+)-\d+)\s*[·.]\s*(.+)$")
HEADING = re.compile(r"^(#{2,6})\s+(.+)$")


def digest(data: bytes) -> str:
    return "sha256:" + hashlib.sha256(data).hexdigest()


def scoped_path(root: Path, relative: str) -> Path:
    path = (root / relative).resolve()
    if not path.is_relative_to(root.resolve()):
        raise ValueError("path escapes the project: " + relative)
    return path


def parse_json(data: bytes):
    def unique_pairs(pairs):
        value = {}
        for key, item in pairs:
            if key in value:
                raise ValueError("duplicate JSON member: " + key)
            value[key] = item
        return value
    return json.loads(data.decode("utf-8-sig"), object_pairs_hook=unique_pairs)


def load_json(path: Path):
    return parse_json(path.read_bytes())


def visible_lines(text: str) -> list[str]:
    lines = []
    fence = None
    for line in text.splitlines():
        marker = re.match(r"^\s*(`{3,}|~{3,})", line)
        if marker:
            token = marker[1]
            if fence is None:
                fence = token
            elif token[0] == fence[0] and len(token) >= len(fence):
                fence = None
            lines.append("")
        else:
            lines.append(line if fence is None else "")
    return lines


def record_area(plan, relative: str, identifier: str, body: str) -> str:
    if identifier.startswith("EX-"):
        return plan["scenario_areas"][identifier.split("-")[1]]
    if identifier.startswith("DS3-DEC-"):
        for name in re.findall(r"\]\((\d\d[^)#]*\.md)(?:#[^)]*)?\)", body):
            area = plan["document_areas"][name[:2]]
            if area != "delivery":
                return area
        return "platform"
    return plan["document_areas"][Path(relative).name[:2]]


def check_acceptance(root: Path, record: dict, claim: dict,
                     identity_field: str = "requirement_content_id") -> None:
    state = claim.get("state")
    if state not in {"pending", "partial", "implemented", "verified", "accepted"}:
        raise ValueError("invalid acceptance state: " + record["id"])
    if state in {"verified", "accepted"}:
        if claim.get(identity_field) != record["content_id"]:
            raise ValueError("evidence targets different requirement content: " + record["id"])
        evidence = claim.get("evidence", [])
        if not evidence or not claim.get("verified_scope"):
            raise ValueError("verified requirement needs evidence and scope: " + record["id"])
        for item in evidence:
            path = scoped_path(root, item["path"])
            if not path.is_file() or digest(path.read_bytes()) != item["content_id"]:
                raise ValueError("evidence content differs: " + item["path"])
        identities = claim.get("source_identities", [])
        if not identities:
            raise ValueError("verified requirement needs implementation identities: " + record["id"])
        for item in identities:
            path = scoped_path(root, item["path"])
            if not path.is_file() or digest(path.read_bytes()) != item["content_id"]:
                raise ValueError("implementation changed since verification: " + item["path"])
    if state == "accepted" and not claim.get("accepted_by"):
        raise ValueError("accepted requirement needs its acceptance authority: " + record["id"])


def collect_design(root: Path, plan: dict) -> tuple[list, list]:
    records = []
    sections = []
    identifiers = set()
    for path in sorted((root / "docs/design").glob("*.md")):
        relative = path.relative_to(root).as_posix()
        data = path.read_bytes()
        lines = visible_lines(data.decode("utf-8-sig"))
        document_area = plan["document_areas"][path.name[:2]]
        for index, line in enumerate(lines):
            heading = HEADING.match(line)
            named = NAMED_HEADING.match(line)
            clause = CLAUSE.match(line)
            if heading and not named:
                sections.append({"file": relative, "line": index + 1,
                                 "title": heading[2], "area": document_area})
            if not named and not clause:
                continue
            identifier = (named or clause)[1]
            if identifier in identifiers:
                raise ValueError("duplicate declared identifier: " + identifier)
            identifiers.add(identifier)
            end = index + 1
            while end < len(lines):
                if CLAUSE.match(lines[end]) or HEADING.match(lines[end]):
                    break
                end += 1
            body = "\n".join(lines[index:end]).strip()
            area_name = record_area(plan, relative, identifier, body)
            area = plan["areas"][area_name]
            kind = "clause"
            if identifier.startswith("EX-"):
                kind = "scenario"
            elif identifier.startswith("DS3-DEC-"):
                kind = "decision"
            record = {
                "id": identifier,
                "kind": kind,
                "title": (named or clause)[2],
                "source": {"file": relative, "line": index + 1, "document_content_id": digest(data)},
                "content_id": digest(body.encode("utf-8")),
                "area": area_name, "owner": area["owner"],
                "entrypoints": area["entrypoints"], "acceptance_method": area["acceptance"],
                "acceptance_state": "pending",
            }
            if "contract_entrypoints" in area:
                record["contract_entrypoints"] = area["contract_entrypoints"]
            claim = plan.get("acceptance_records", {}).get(identifier)
            if claim is not None:
                check_acceptance(root, record, claim)
                record["acceptance_state"] = claim["state"]
                record["acceptance_record"] = claim
            records.append(record)
    unknown = set(plan.get("acceptance_records", {})) - identifiers
    if unknown:
        raise ValueError("acceptance names undeclared requirements: " + ", ".join(sorted(unknown)))
    return records, sections


def validate_graph(nodes: dict, dependency_field: str) -> None:
    visiting = set()
    complete = set()

    def visit(identifier):
        if identifier in complete:
            return
        if identifier in visiting:
            raise ValueError("cyclic delivery dependency: " + identifier)
        visiting.add(identifier)
        for dependency in nodes[identifier][dependency_field]:
            if dependency not in nodes:
                raise ValueError("unknown delivery dependency: " + dependency)
            visit(dependency)
        visiting.remove(identifier)
        complete.add(identifier)

    for identifier in nodes:
        visit(identifier)


def collect_deliverables(root: Path, plan: dict, records: list) -> tuple[list, str]:
    path = scoped_path(root, plan["delivery_specification"])
    specification = load_json(path)
    if specification.get("schema") != "worldloom.delivery-specification/1":
        raise ValueError("unsupported delivery specification")
    stages = {item["id"] for item in plan["milestones"]}
    deliverables = specification["deliverables"]
    validate_graph(deliverables, "dependencies")
    indexed = []
    for identifier, item in deliverables.items():
        contracts = item.get("contract_entrypoints", [])
        if item["milestone"] not in stages or not item["description"] or not item["acceptance"] or not (item["entrypoints"] or contracts):
            raise ValueError("incomplete deliverable: " + identifier)
        for dependency in item["dependencies"]:
            if int(deliverables[dependency]["milestone"][1:]) > int(item["milestone"][1:]):
                raise ValueError("deliverable depends on a later milestone: " + identifier)
        for relative in item["entrypoints"] + contracts:
            if not scoped_path(root, relative).exists():
                raise ValueError("deliverable entrypoint is missing: " + relative)
        entry = dict(item, id=identifier, content_id=digest(encode(item).encode("utf-8")), state="pending")
        claim = plan.get("delivery_records", {}).get(identifier)
        if claim is not None:
            check_acceptance(root, entry, claim, "deliverable_content_id")
            entry["state"] = claim["state"]
            entry["verification"] = claim
        indexed.append(entry)
    unknown = set(plan.get("delivery_records", {})) - deliverables.keys()
    if unknown:
        raise ValueError("verification names undeclared deliverables: " + ", ".join(sorted(unknown)))
    mappings = specification["requirements"]
    if set(mappings) != {record["id"] for record in records}:
        raise ValueError("delivery mappings must cover every declared requirement exactly")
    scenarios = {record["id"] for record in records if record["kind"] == "scenario"}
    for record in records:
        mapping = mappings[record["id"]]
        if set(mapping) != {"final_milestone", "deliverables", "scenarios", "implementation_state"}:
            raise ValueError("invalid requirement mapping fields: " + record["id"])
        milestone = mapping["final_milestone"]
        obligations = mapping["deliverables"]
        if milestone not in stages or not obligations or len(set(obligations)) != len(obligations):
            raise ValueError("invalid requirement delivery mapping: " + record["id"])
        for identifier in obligations:
            if identifier not in deliverables or int(deliverables[identifier]["milestone"][1:]) > int(milestone[1:]):
                raise ValueError("requirement delivery exceeds its final milestone: " + record["id"])
        if not mapping["scenarios"] or not set(mapping["scenarios"]).issubset(scenarios):
            raise ValueError("requirement has invalid acceptance scenarios: " + record["id"])
        if mapping["implementation_state"] not in {"planned", "partial", "implemented", "verified"}:
            raise ValueError("invalid implementation state: " + record["id"])
        if mapping["implementation_state"] == "verified" and record["acceptance_state"] not in {"verified", "accepted"}:
            raise ValueError("verified implementation needs matching evidence: " + record["id"])
        record.update(mapping)
        record["milestone"] = milestone
    return indexed, digest(path.read_bytes())


def milestone_readiness(index: dict, milestone: str, plan: dict) -> dict:
    limit = int(milestone[1:])
    passed = {"verified", "accepted"}
    deliveries = [item["id"] for item in index["deliverables"]
                  if int(item["milestone"][1:]) <= limit and item["state"] not in passed]
    requirements = [item["id"] for item in index["requirements"]
                    if int(item["final_milestone"][1:]) <= limit and item["acceptance_state"] not in passed]
    pending = deliveries + requirements
    if milestone == "M9":
        if plan.get("performance", {}).get("measurement_state") != "passed":
            pending.append("performance-and-stability")
        if plan.get("release_acceptance", {}).get("state") != "accepted":
            pending.append("author-product-acceptance")
    return {"id": milestone, "ready": not pending, "pending": pending,
            "pending_deliverables": deliveries, "pending_requirements": requirements}


def build_index(root: Path, plan: dict) -> dict:
    milestones = {item["id"]: item for item in plan["milestones"]}
    if len(milestones) != len(plan["milestones"]):
        raise ValueError("duplicate milestone identity")
    validate_graph(milestones, "requires")
    for name, area in plan["areas"].items():
        contracts = area.get("contract_entrypoints", [])
        if not (area["entrypoints"] or contracts) or not area["acceptance"]:
            raise ValueError("incomplete implementation area: " + name)
        for relative in area["entrypoints"] + contracts:
            if not scoped_path(root, relative).is_file():
                raise ValueError("implementation entrypoint is missing: " + relative)
    records, sections = collect_design(root, plan)
    deliverables, specification_id = collect_deliverables(root, plan, records)
    if plan.get("release_acceptance", {}).get("state") == "accepted":
        check_acceptance(root, {"id": "author-product-acceptance", "content_id": specification_id},
                         plan["release_acceptance"], "deliverable_content_id")
    public_headers = [{"path": path.relative_to(root).as_posix(), "content_id": digest(path.read_bytes())}
                      for path in sorted((root / "src").glob("*/include/**/*.hpp"))]
    documents = [{"path": path.relative_to(root).as_posix(), "content_id": digest(path.read_bytes())}
                 for path in sorted((root / "docs/design").glob("*.md"))]
    return {"schema": "worldloom.delivery-index/2", "release": plan["release"],
            "plan_content_id": digest(json.dumps(plan, ensure_ascii=False, sort_keys=True).encode("utf-8")),
            "delivery_specification_content_id": specification_id,
            "requirements": records, "deliverables": deliverables,
            "document_sections": sections, "public_headers": public_headers,
            "documents": documents, "reference_catalogs": plan["reference_catalogs"]}


def inspect_catalogs(root: Path, plan: dict, required: bool) -> list:
    results = []
    for catalog in plan["reference_catalogs"]:
        path = scoped_path(root, catalog["path"])
        if not path.is_file():
            if required:
                raise ValueError("reference catalog is unavailable: " + catalog["id"])
            results.append({"id": catalog["id"], "availability": "unavailable"})
            continue
        value = load_json(path)
        content_id = digest(path.read_bytes())
        if content_id != catalog["content_id"]:
            raise ValueError("reference catalog content differs: " + catalog["id"])
        version = value["source"]["version"]
        actual_version = version["id"] if isinstance(version, dict) else version
        if actual_version != catalog["version"]:
            raise ValueError("reference catalog version differs: " + catalog["id"])
        result = {"id": catalog["id"], "availability": "present", "content_id": content_id,
                  "summary": value["summary"], "coverage": value["coverage"]}
        if "behavior_catalog" in catalog:
            behavior = catalog["behavior_catalog"]
            behavior_path = scoped_path(root, behavior["path"])
            if not behavior_path.is_file():
                if required:
                    raise ValueError("behavior catalog is unavailable: " + catalog["id"])
                result["behavior_catalog"] = {"availability": "unavailable"}
            else:
                observed = load_json(behavior_path)
                if digest(behavior_path.read_bytes()) != behavior["content_id"] or \
                   observed.get("source_catalog_content_id") != content_id or \
                   observed.get("version") != actual_version or observed.get("game") != catalog["id"]:
                    raise ValueError("behavior catalog source or version differs: " + catalog["id"])
                result["behavior_catalog"] = {"availability": "present", "summary": observed["summary"],
                                              "open_behavior_families": observed["open_behavior_families"]}
        results.append(result)
    return results


def encode(value: dict) -> str:
    return json.dumps(value, ensure_ascii=False, indent=2) + "\n"


def atomic_write(path: Path, text: str) -> None:
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                                         dir=path.parent, delete=False) as output:
            temporary = Path(output.name)
            output.write(text)
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, path)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--require-catalogs", action="store_true", help="require the local original-version catalogs")
    parser.add_argument("--require-milestone", choices=["M" + str(i) for i in range(10)])
    parser.add_argument("--report", type=Path, help="write the inspection result outside source-controlled files")
    args = parser.parse_args()
    plan = load_json(ROOT / PLAN_PATH)
    index = build_index(ROOT, plan)
    catalogs = inspect_catalogs(ROOT, plan, args.require_catalogs)
    report = {"schema": "worldloom.delivery-inspection/1",
              "counts": dict(Counter(item["kind"] for item in index["requirements"])),
              "public_headers": len(index["public_headers"]),
              "acceptance": dict(Counter(item["acceptance_state"] for item in index["requirements"])),
              "catalogs": catalogs}
    if args.require_milestone:
        report["milestone"] = milestone_readiness(index, args.require_milestone, plan)
    if args.report:
        destination = args.report.resolve()
        if not destination.is_relative_to((ROOT / "runs").resolve()):
            raise ValueError("inspection report must be placed under the project runs directory")
        destination.parent.mkdir(parents=True, exist_ok=True)
        atomic_write(destination, encode(report))
    print(json.dumps(report, ensure_ascii=True))
    return 0 if not report.get("milestone", {}).get("pending") else 2


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("delivery check failed: " + str(error), file=sys.stderr)
        raise SystemExit(1)
