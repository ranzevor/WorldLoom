from __future__ import annotations

import argparse
import copy
import importlib.util
import json
import re
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

# 由静态字段补丁和线性布局生成非空迁移期望，供执行回归逐字段比较。


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    previous = sys.dont_write_bytecode
    try:
        sys.dont_write_bytecode = True
        spec.loader.exec_module(result)
    finally:
        sys.dont_write_bytecode = previous
    return result


def prefix(source):
    address = copy.deepcopy(source["address"])
    rule = {"id_hex": b"probe-relation".hex(), "version": 1, "content_fingerprint": 203}
    request = {"address": address, "actor": 41, "target": 41, "rule_id": 12,
               "request_id": 102, "expected_revision": 0, "at_time": None,
               "parameters_hex": "", "action_id": 0, "requested_state": 1}
    origin = {"address": address, "event_id": 3, "revision": 3, "time": -17,
              "kind": 2, "entity": 0, "action_id": 2, "rule_id": 12,
              "time_domain": 9, "definition_version": 2, "time_domain_version": 3}
    phase = {"state": 5, "revision": 3, "time": -17, "effects_applied": True,
             "reason_hex": "", "reaction_rounds": 0, "derived_event_count": 0,
             "rule_source": rule, "relation_effect_count": 1,
             "relation_changes": [{"kind": 1, "identity": 1}],
             "relation_contributions": [{"role": 1, "evaluator_index": 0, "round": 0,
                                         "effect_begin": 0, "effect_count": 1}], "origin": origin}
    action = {"action_id": 2, "request": copy.deepcopy(request), **copy.deepcopy(phase),
              "phases": [copy.deepcopy(phase)]}
    # 即时行动记录保持原请求的action_id与requested_state默认值。
    receipt = {"error_code": 0, "action_id": 2, **copy.deepcopy(phase)}
    cached = {"request_id": 102, "kind": 1, "request": copy.deepcopy(request), "receipt": receipt}
    event = {"event_id": 3, "kind": 2, "address": address, "revision": 3, "time": -17,
             "action_id": 2, "rule_id": 12, "mutation_count": 0, "reaction_rounds": 0,
             "derived_event_count": 0, "entity_identity": 0, "relation_effect_count": 1,
             "origin": copy.deepcopy(origin)}
    fact = {"identity": 1, "spec": {"type": {"type_id": 100, "version": 1},
            "endpoints": [{"role_id": 2, "entity": 41}],
            "attributes": [{"attribute_id": 8, "value": {"kind": 2, "value": 7}}],
            "begin": -17, "planned_end": None},
            "created": {"address": address, "revision": 3, "time": -17, "action_id": 2, "rule_id": 12},
            "closed": None}
    return action, cached, event, fact, rule


def attach_prefix(checkpoint, pieces, advanced=False):
    result = copy.deepcopy(checkpoint)
    action, cached, event, fact, _ = pieces
    if advanced:
        # 源创建前缀占用一个版本、事件和关系身份；后续独立期望按同一偏移平移。
        result["revision"] += 1
        result["next_event_id"] += 1
        current = result["actions"][0]
        current["revision"] += 1
        current["origin"]["revision"] += 1
        current["origin"]["event_id"] += 1
        for phase in current["phases"][1:]:
            phase["revision"] += 1
            phase["origin"]["revision"] += 1
            phase["origin"]["event_id"] += 1
            for change in phase["relation_changes"]:
                change["identity"] += 1
        for change in current["relation_changes"]:
            change["identity"] += 1
        for old_event in result["events"][2:]:
            old_event["revision"] += 1
            old_event["event_id"] += 1
            old_event["origin"]["revision"] += 1
            old_event["origin"]["event_id"] += 1
        for old_fact in result["relations"]["facts"]:
            old_fact["identity"] += 1
            old_fact["created"]["revision"] += 1
        result["relations"]["next_relation_id"] += 1
    else:
        result["revision"] = 3
        result["next_event_id"] = 4
        result["relations"]["next_relation_id"] = 2
    result["next_action_id"] = 3
    result["actions"].append(copy.deepcopy(action))
    result["receipts"].append(copy.deepcopy(cached))
    result["events"].insert(2, copy.deepcopy(event))
    result["relations"]["facts"].insert(0, copy.deepcopy(fact))
    return result


def independent_plan(g, case, byte_rows):
    w = g.PlanWriter()
    def segment(name, action):
        begin = len(w.data)
        action()
        w.segment(name, begin)
    segment("P1", lambda: (w.n("schema_version", 2, 4), w.named("key", "p"), w.n("version", 1, 8)))
    segment("P2", lambda: (w.n("strategy", 2, 1), w.named("source_key", "a"),
        w.context("source_context", case["source_checkpoint"]), w.bytes_binding("source_bytes", byte_rows["source"])))
    segment("P3", lambda: (w.named("target_key", "z"), w.context("target_context", case["target_checkpoint"])))
    segment("P4", lambda: (w.n("relation_options_policy", 2, 1), w.n("time_policy", 1, 1)))
    segment("P5", lambda: (w.n("dispatch_policy_schema", 1, 4),
        w.n("source_dispatch", case["source_dispatch"]["action"], 1), w.n("target_dispatch", 2, 1)))
    segment("P6", lambda: (w.options("source_options", case["source_checkpoint"]["relations"]["options"]),
        w.options("target_options", case["target_checkpoint"]["relations"]["options"])))
    segment("P7", lambda: w.reference("converter", "c"))
    def entity(p, value):
        w.identity(p + ".source", value); w.identity(p + ".target", value); w.n(p + ".policy", 1, 1)
    segment("P8", lambda: w.array("entities", [{"world_id": 1201, "branch_id": 4, "value": 41}], entity))
    def field(p, value):
        w.n(p + ".operation", 1, 1)
        w.optional(p + ".source", value["field_id"], w.field); w.optional(p + ".target", value["field_id"], w.field)
        w.optional(p + ".source_value", value["value"], w.prop); w.optional(p + ".target_value", value["value"], w.prop)
        w.text(p + ".meaning_before", "m"); w.text(p + ".meaning_after", "m")
        w.text(p + ".unit_before", ""); w.text(p + ".unit_after", "")
        w.n(p + ".converter.presence", 0, 1); w.n(p + ".conversion_policy", 0, 1)
        w.n(p + ".inverse_converter.presence", 0, 1)
    segment("P9", lambda: w.array("fields", case["source_checkpoint"]["entities"][0]["fields"], field))
    segment("P10", lambda: w.array("losses", [], lambda p, value: None))
    def old_rule(p, value):
        w.n(p + ".rule_id", value["request"]["rule_id"], 8); w.source(p + ".source", value["rule_source"])
        w.n(p + ".retention_policy", 1, 1)
    segment("P11", lambda: w.array("old_rules", case["source_checkpoint"]["actions"], old_rule))
    active = case["source_checkpoint"]["active_actions"][0]
    def pending(p, value):
        w.identity(p + ".action", {**value["start_origin"]["address"], "value": value["action_id"]})
        w.n(p + ".state", value["state"], 1); w.n(p + ".started_revision", value["started_revision"], 8)
        w.s(p + ".started_time", value["started_time"]); w.source(p + ".rule_source", value["rule_source"])
        w.n(p + ".reservation_policy", 1, 1); w.n(p + ".request_scope_policy", 1, 1)
    segment("P12", lambda: w.array("pending", [active], pending))
    def default(p, value):
        w.n(p + ".rule_id", value["rule_id"], 8); w.source(p + ".source", value["source"])
    segment("P13", lambda: w.array("target_defaults", case["target_defaults"], default))
    def exact(p, value):
        w.identity(p + ".action", value["action"]); default(p, value); w.n(p + ".policy", value["policy"], 1)
    segment("P14", lambda: w.array("exact_active_policies", case["exact_active_policies"], exact))
    segment("P15", lambda: w.array("manual_items", [], lambda p, value: None))
    segment("P16", lambda: w.n("supplement_presence", 0, 1))
    segment("P17", lambda: (w.n("recovery_kind", 1, 1), w.reference("recovery", "r"), w.n("retain_source", 1, 1)))
    specs = [{"kind": 1, "boundary": 2, "comparison": 1, "state": 1},
             {"kind": 3, "boundary": 1, "comparison": 3, "state": 2},
             {"kind": 3, "boundary": 2, "comparison": 3, "state": 2 if case["include_query2"] else 1},
             {"kind": 4, "boundary": 2, "comparison": 4, "state": 1},
             {"kind": 5, "boundary": 3, "comparison": 5, "state": 1}]
    specs += [{"kind": 6, "boundary": 2, "comparison": 6, "state": 1, "scenario": scene} for scene in case["scenarios"]]
    if case["include_query2"]:
        specs.append({"kind": 2, "boundary": 3, "comparison": 2, "state": 1})
    def query(p, value):
        number = specs.index(value) + 1
        w.n(p + ".kind", value["kind"], 1); w.reference(p + ".reference", "q" + str(number).zfill(2))
        w.n(p + ".boundary", value["boundary"], 1); w.n(p + ".comparison", value["comparison"], 1)
        if value["kind"] == 1:
            w.field(p + ".field", 0)
        elif value["kind"] == 3:
            w.n(p + ".type.type_id", 100, 8); w.n(p + ".type.version", 2, 8)
        w.n(p + ".expected_state", value["state"], 1)
        if value["kind"] == 1:
            w.prop(p + ".expected", {"kind": 2, "value": 14})
        elif value["kind"] == 3 and value["state"] == 1:
            w.entries += 1; w.definition(p + ".expected", case["target_checkpoint"]["relations"]["options"]["types"][1])
        elif value["kind"] == 4:
            w.limits(p + ".expected", case["target_checkpoint"]["relations"]["options"]["limits"])
        elif value["kind"] in [2, 5]:
            w.n(p + ".expected", 1, 1)
        elif value["kind"] == 6:
            w.probe(p + ".expected", value["scenario"], case["target_checkpoint"], byte_rows)
    segment("P18", lambda: w.array("queries", specs, query))
    return w, w.entries


def main():
    parser = argparse.ArgumentParser(
        description="从固定字段重建非空关系历史的 schema2 迁移执行样本",
        usage="%(prog)s --output <项目外部新目录>")
    parser.add_argument("--output", required=True, help="项目外部尚不存在的临时输出目录")
    args = parser.parse_args()
    writer_path = ROOT / "tools/generate_migration_schema2_samples.py"
    fields_path = ROOT / "tools/migration_schema2_fields.json"
    golden_path = ROOT / "tests/support/world_migration_schema2_golden.hpp"
    g = module(writer_path, "nonempty_independent_writer")
    out = g.output_directory(args.output)
    cases = g.full_cases(g.strict(fields_path))
    old_header = golden_path.read_text(encoding="utf-8")
    old_arrays = {name: bytes(int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]{2})", body))
        for name, body in re.findall(r"inline constexpr u8 (\w+)\[\] = \{(.*?)\};", old_header, re.S)}
    header = ["#pragma once", "", "#include <worldloom/kernel/world_migration.hpp>", "#include <array>",
              "#include <span>", "#include <string_view>", "", "namespace worldloom::tests::ex2_nonempty_fixed {",
              "using namespace kernel;", ""]
    out.mkdir(parents=True)
    def save(name, raw):
        path = out / name
        require(path.resolve().is_relative_to(out), "输出路径超出指定目录")
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as stream:
            stream.write(raw)
    for index, case in enumerate(cases):
        require(bytes(g.checkpoint(case["source_checkpoint"]).data) == old_arrays[f"kSample{index}_source"], "原黄金源字节不符")
        require(bytes(g.checkpoint(case["target_checkpoint"]).data) == old_arrays[f"kSample{index}_target"], "原黄金目标字节不符")
        pieces = prefix(case["source_checkpoint"])
        case["source_checkpoint"] = attach_prefix(case["source_checkpoint"], pieces)
        case["target_checkpoint"] = attach_prefix(case["target_checkpoint"], pieces)
        case["target_defaults"].append({"rule_id": 12, "source": pieces[-1]})
        after_rows = []
        for scene in case["scenarios"]:
            for number, step in enumerate(scene["steps"], 1):
                receipt = step["receipt"]
                receipt["revision"] += 1
                receipt["origin"]["revision"] += 1
                receipt["origin"]["event_id"] += 1
                for change in receipt["relation_changes"]:
                    change["identity"] += 1
                step["after_checkpoint"] = attach_prefix(step["after_checkpoint"], pieces, True)
                after_rows.append((f"scenario-{scene['scenario']}-step-{number}", step["after_checkpoint"]))
        all_rows = [("source", case["source_checkpoint"]), ("target-first", case["target_checkpoint"])] + after_rows
        byte_rows = {}
        for name, checkpoint in all_rows:
            require(checkpoint["relations"]["facts"][0] == pieces[3], "历史事实发生变化")
            require(checkpoint["receipts"] == case["source_checkpoint"]["receipts"], "旧缓存发生变化")
            require(checkpoint["entities"][0]["fields"][0]["value"]["value"] == (17 if name.startswith("scenario-3") else 14), "预约字段独立期望不符")
            require(checkpoint["next_action_id"] == 3, "探测不得发行新行动")
            raw_writer = g.checkpoint(checkpoint)
            g.verify_offsets(raw_writer)
            byte_rows[name] = bytes(raw_writer.data)
            save(case["name"] + "/" + name + ".wlc", byte_rows[name])
            header += g.array_lines(f"kSample{index}_" + name.replace("-", "_"), byte_rows[name])
        plan, _ = independent_plan(g, case, byte_rows)
        at = 0
        for row in plan.offsets:
            require(row["begin"] == at and row["end"] - row["begin"] == row["bytes"], "Plan2字段偏移不连续")
            require(bytes(plan.data[row["begin"]:row["end"]]).hex() == row["hex"], "Plan2字段原字节不符")
            at = row["end"]
        require(at == len(plan.data), "Plan2字段覆盖不完整")
        save(case["name"] + "/plan2.raw", bytes(plan.data))
        header += g.array_lines(f"kSample{index}_plan", bytes(plan.data))
        journal = g.journal(case["target_checkpoint"], byte_rows["target-first"])
        save(case["name"] + "/target-first.wlj", journal)
        header += g.array_lines(f"kSample{index}_journal", journal)
        save(case["name"] + "/fields.json", (json.dumps(case, ensure_ascii=False, indent=2) + "\n").encode())
    header += ["struct Sample {", "    std::string_view name;", "    std::span<const u8> source, target, plan, journal;",
               "    std::array<std::span<const u8>, 4> after;", "};", "inline constexpr Sample samples[] = {"]
    for index, case in enumerate(cases):
        header.append('    {"' + case["name"] + '", kSample' + str(index) + '_source, kSample' + str(index) +
            '_target_first, kSample' + str(index) + '_plan, kSample' + str(index) + '_journal, {kSample' + str(index) +
            '_scenario_1_step_1, kSample' + str(index) + '_scenario_2_step_1, kSample' + str(index) +
            '_scenario_2_step_2, kSample' + str(index) + '_scenario_3_step_1}},')
    header += ["};", "}", ""]
    save("ex2_nonempty_fixed.hpp", "\n".join(header).encode())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
