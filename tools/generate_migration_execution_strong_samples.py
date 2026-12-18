from __future__ import annotations

import argparse
import copy
import struct
import sys
sys.dont_write_bytecode = True
import importlib.util
from pathlib import Path


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def load(path):
    specification = importlib.util.spec_from_file_location('migration_independent_encoder', path)
    encoder = importlib.util.module_from_spec(specification)
    specification.loader.exec_module(encoder)
    return encoder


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
        w.n(p + '.operation', value['operation'], 1)
        w.optional(p + '.source', value['source'], w.field); w.optional(p + '.target', value['target'], w.field)
        w.optional(p + '.source_value', value['source_value'], w.prop); w.optional(p + '.target_value', value['target_value'], w.prop)
        w.text(p + '.meaning_before', 'm' if value['source'] is not None else '')
        w.text(p + '.meaning_after', 'm' if value['target'] is not None else '')
        w.text(p + '.unit_before', ''); w.text(p + '.unit_after', '')
        w.n(p + '.converter.presence', 0, 1); w.n(p + '.conversion_policy', 0, 1)
        w.n(p + '.inverse_converter.presence', 0, 1)
    segment('P9', lambda: w.array('fields', case['field_mappings'], field))
    def loss(p, value):
        w.n(p + '.kind', 1, 1); w.field(p + '.source', 1); w.prop(p + '.source_value', value)
        w.text(p + '.meaning', 'm'); w.text(p + '.reason', 'remove old dependency')
        w.n(p + '.retention_policy', 1, 1)
    segment('P10', lambda: w.array('losses', case['losses'], loss))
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
    specs += [{'kind': 1, 'boundary': 2, 'comparison': 1,
        'state': 2 if row['target'] is None else 1,
        'field_id': row['target'] if row['target'] is not None else row['source'],
        'expected': row['target_value']} for row in case['field_mappings'] if row['operation'] != 1]
    specs += [{"kind": 6, "boundary": 2, "comparison": 6, "state": 1, "scenario": scene} for scene in case["scenarios"]]
    if case["include_query2"]:
        specs.append({"kind": 2, "boundary": 3, "comparison": 2, "state": 1})
    def query(p, value):
        number = specs.index(value) + 1
        w.n(p + ".kind", value["kind"], 1); w.reference(p + ".reference", "q" + str(number).zfill(2))
        w.n(p + ".boundary", value["boundary"], 1); w.n(p + ".comparison", value["comparison"], 1)
        if value["kind"] == 1:
            w.field(p + ".field", value.get("field_id", 0))
        elif value["kind"] == 3:
            w.n(p + ".type.type_id", 100, 8); w.n(p + ".type.version", 2, 8)
        w.n(p + ".expected_state", value["state"], 1)
        if value["kind"] == 1 and value["state"] == 1:
            w.prop(p + ".expected", value.get("expected", {"kind": 2, "value": 14}))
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


def independent_checkpoint(g, cp):
    require(len(cp['relations']['facts']) <= cp['relations']['options']['limits']['max_facts'], "迁移样本结构不匹配")
    zero = copy.deepcopy(cp)
    forks = zero['branch']['forks']
    zero['branch']['forks'] = []
    initial = g.checkpoint(zero)
    g.verify_offsets(initial)
    require(len(initial.data) >= 32 and bytes(initial.data[:8]) == struct.pack('<II', 0x31434C57, 3),
            'independent checkpoint envelope layout differs')
    require(bytes(initial.data[-8:]) == bytes(8), 'independent empty fork-count tail differs')
    if not forks: return bytes(initial.data)
    edge_writer = g.Writer()
    edge_writer.n('forks.count', len(forks), 8)
    for index, edge in enumerate(forks):
        p = f'forks[{index}]'
        edge_writer.address(p + '.parent', edge['parent'])
        edge_writer.address(p + '.child', edge['child'])
        edge_writer.n(p + '.revision', edge['revision'], 8)
        edge_writer.s(p + '.time', edge['time'])
        edge_writer.n(p + '.time_domain', edge['time_domain'], 4)
        for key in ('definition_version', 'time_domain_version', 'event_prefix'):
            edge_writer.n(p + '.' + key, edge[key], 8)
        edge_writer.origin(p + '.anchor', edge['anchor'])
    payload = bytes(initial.data[24:-8]) + bytes(edge_writer.data)
    return struct.pack('<IIQQ', 0x31434C57, 3, len(payload), g.fnv(payload)) + payload

def relative_name(name):
    require(isinstance(name, str) and name and not any(value in name for value in ('\\', ':', '\x00')),
            'invalid artifact relative path')
    parts = name.split('/')
    require(all(part and part not in ('.', '..') for part in parts), 'invalid artifact relative path')
    return parts


def target_path(root, name):
    parts = relative_name(name)
    current = root
    require(root.is_dir() and not root.is_symlink(), 'invalid output root')
    for part in parts:
        current = current / part
        require(not current.is_symlink(), 'artifact path contains symbolic link')
        require(current.resolve().is_relative_to(root.resolve(strict=True)), 'artifact path escapes output')
    return current


def exclusive_bytes(root, name, raw):
    path = target_path(root, name)
    path.parent.mkdir(parents=True, exist_ok=True)
    path = target_path(root, name)
    with path.open('xb') as stream:
        stream.write(raw)
    return path


def generate(fields, encoder):
    require(fields['schema_version'] == 1, 'unsupported independent fields version')
    names = [item['fields']['name'] for item in fields['cases']]
    require(len(names) == len(set(names)) and all(len(relative_name(name)) == 1 for name in names), 'duplicate or invalid case name')
    paths = [item['relative'] for item in fields['artifacts']]
    require(len(paths) == len(set(paths)), 'duplicate artifact path')
    for name in paths:
        relative_name(name)
    generated = {}
    for item in fields['cases']:
        case = item['fields']
        byte_rows = {}
        rows = [('source', case['source_checkpoint']), ('target-first', case['target_checkpoint'])]
        rows += [('scenario-' + str(scene['scenario']) + '-step-' + str(number), step['after_checkpoint'])
                 for scene in case['scenarios'] for number, step in enumerate(scene['steps'], 1)]
        for name, checkpoint in rows:
            byte_rows[name] = independent_checkpoint(encoder, checkpoint)
            generated[case['name'] + '/' + name + '.wlc'] = byte_rows[name]
        plan, unused_entries = independent_plan(encoder, case, byte_rows)
        generated[case['name'] + '/plan2.raw'] = bytes(plan.data)
        generated[case['name'] + '/target-first.wlj'] = encoder.journal(case['target_checkpoint'], byte_rows['target-first'])
    require(set(generated) == {row['relative'] for row in fields['artifacts']}, 'independent artifact collection differs')
    header = ['#pragma once', '', '#include <worldloom/kernel/world_migration_execution.hpp>',
              '#include <span>', '#include <string_view>', '',
              'namespace worldloom::tests::migration_execution_schema2_strong {', 'using namespace kernel;', '']
    for index, row in enumerate(fields['artifacts']):
        raw = generated[row['relative']]
        require(len(raw) == row['bytes'], 'independent fixed byte length differs: ' + row['relative'])
        header += encoder.array_lines('kStrongArtifact' + str(index), raw)
    header += ['struct FixedArtifact {std::string_view relative; std::span<const u8> bytes;};',
               'inline constexpr FixedArtifact fixed_artifacts[] = {']
    for index, row in enumerate(fields['artifacts']):
        header.append('    {"' + row['relative'] + '", kStrongArtifact' + str(index) + '},')
    header += ['};', '}', '']
    return ('\n'.join(header)).encode('utf-8'), generated


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--fields', type=Path, default=Path(__file__).with_name('migration_execution_strong_fields.json'))
    parser.add_argument('--encoder', type=Path, default=Path(__file__).with_name('generate_migration_schema2_samples.py'))
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()
    encoder = load(args.encoder)
    output_dir = encoder.output_directory(args.output_dir)
    current = args.output_dir.expanduser().absolute()
    while current != current.parent:
        require(not current.is_symlink(), 'output path contains symbolic link')
        current = current.parent
    header, artifacts = generate(encoder.strict(args.fields), encoder)
    output_dir.mkdir(parents=True)
    exclusive_bytes(output_dir, 'world_migration_execution_schema2_strong_fixed_bytes.hpp', header)
    for name, raw in artifacts.items():
        exclusive_bytes(output_dir, name, raw)


if __name__ == '__main__':
    main()
