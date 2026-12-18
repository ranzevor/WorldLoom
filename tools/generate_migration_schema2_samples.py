from __future__ import annotations

import argparse
import copy
import hashlib
import json
from pathlib import Path
import re
import struct


ROOT = Path(__file__).resolve().parents[1]
FIELDS = Path(__file__).with_name('migration_schema2_fields.json')

# WLC3 和 Plan/WLM1/2 按契约逐字段写入；预期字节不调用引擎编解码。



def require(ok, message):
    if not ok:
        raise ValueError(message)

def fnv(raw):
    value = 14695981039346656037
    for byte in raw:
        value = (value ^ byte) * 1099511628211 & (1 << 64) - 1
    return value

def strict(path):

    def pairs(values):
        result = {}
        for key, value in values:
            require(key not in result, 'duplicate JSON key: ' + key)
            result[key] = value
        return result
    return json.loads(path.read_bytes(), object_pairs_hook=pairs, parse_constant=lambda x: (_ for _ in ()).throw(ValueError('invalid JSON constant')))

class Writer:

    def __init__(self):
        self.data = bytearray()
        self.offsets = []

    def raw(self, path, raw, kind):
        begin = len(self.data)
        self.data.extend(raw)
        self.offsets.append({'path': path, 'begin': begin, 'end': len(self.data), 'bytes': len(raw), 'kind': kind, 'hex': raw.hex()})

    def n(self, path, value, width):
        require(type(value) is int or type(value) is bool, 'nonintegral field: ' + path)
        self.raw(path, int(value).to_bytes(width, 'little'), 'u' + str(width * 8))

    def s(self, path, value):
        require(type(value) is int, 'nonsigned field: ' + path)
        self.raw(path, value.to_bytes(8, 'little', signed=True), 'i64')

    def text(self, path, raw):
        raw = raw.encode('utf-8') if isinstance(raw, str) else raw
        self.n(path + '.bytes', len(raw), 8)
        self.raw(path + '.data', raw, 'raw_text')

    def array(self, path, values, emit):
        self.n(path + '.count', len(values), 8)
        for index, value in enumerate(values):
            emit(path + '[' + str(index) + ']', value)

    def optional(self, path, value, emit):
        self.n(path + '.presence', value is not None, 1)
        if value is not None:
            emit(path, value)

    def address(self, path, value):
        self.n(path + '.world_id', value['world_id'], 8)
        self.n(path + '.branch_id', value['branch_id'], 8)

    def prop(self, path, value):
        kind = value['kind']
        self.n(path + '.kind', kind, 1)
        if kind == 0:
            require(value.get('value') is None, 'nonempty monostate')
        elif kind == 1:
            self.n(path + '.value', value['value'], 1)
        elif kind == 2:
            self.s(path + '.value', value['value'])
        elif kind == 3:
            self.n(path + '.value', value['value'], 8)
        elif kind == 4:
            self.n(path + '.bits', int(value['value'], 16), 8)
        elif kind == 5:
            self.text(path + '.value', bytes.fromhex(value['value']))
        else:
            raise ValueError('unknown property tag')

    def source(self, path, value):
        self.text(path + '.id', bytes.fromhex(value['id_hex']))
        self.n(path + '.version', value['version'], 8)
        self.n(path + '.content_fingerprint', value['content_fingerprint'], 8)

    def origin(self, path, value):
        self.address(path + '.address', value['address'])
        self.n(path + '.event_id', value['event_id'], 8)
        self.n(path + '.revision', value['revision'], 8)
        self.s(path + '.time', value['time'])
        self.n(path + '.kind', value['kind'], 1)
        for name in ['entity', 'action_id', 'rule_id']:
            self.n(path + '.' + name, value[name], 8)
        self.n(path + '.time_domain', value['time_domain'], 4)
        self.n(path + '.definition_version', value['definition_version'], 8)
        self.n(path + '.time_domain_version', value['time_domain_version'], 8)

    def request(self, path, value):
        self.address(path + '.address', value['address'])
        for name in ['actor', 'target', 'rule_id', 'request_id', 'expected_revision']:
            self.n(path + '.' + name, value[name], 8)
        self.optional(path + '.at_time', value['at_time'], self.s)
        self.text(path + '.parameters', bytes.fromhex(value['parameters_hex']))
        self.n(path + '.action_id', value['action_id'], 8)
        self.n(path + '.requested_state', value['requested_state'], 1)

    def phase(self, path, value):
        self.n(path + '.state', value['state'], 1)
        self.n(path + '.revision', value['revision'], 8)
        self.s(path + '.time', value['time'])
        self.n(path + '.effects_applied', value['effects_applied'], 1)
        self.text(path + '.reason', bytes.fromhex(value['reason_hex']))
        self.n(path + '.reaction_rounds', value['reaction_rounds'], 4)
        self.n(path + '.derived_event_count', value['derived_event_count'], 4)

    def receipt(self, path, value):
        self.n(path + '.error_code', value['error_code'], 4)
        self.n(path + '.action_id', value['action_id'], 8)
        self.n(path + '.revision', value['revision'], 8)
        self.s(path + '.time', value['time'])
        self.n(path + '.state', value['state'], 1)
        self.n(path + '.effects_applied', value['effects_applied'], 1)
        self.text(path + '.reason', bytes.fromhex(value['reason_hex']))
        self.n(path + '.reaction_rounds', value['reaction_rounds'], 4)
        self.n(path + '.derived_event_count', value['derived_event_count'], 4)

    def metadata(self, path, value):
        self.source(path + '.rule_source', value['rule_source'])
        self.n(path + '.relation_effect_count', value['relation_effect_count'], 4)

        def change(p, v):
            self.n(p + '.kind', v['kind'], 1)
            self.n(p + '.identity', v['identity'], 8)

        def contribution(p, v):
            self.n(p + '.role', v['role'], 1)
            for name in ['evaluator_index', 'round', 'effect_begin', 'effect_count']:
                self.n(p + '.' + name, v[name], 4)
        self.array(path + '.relation_changes', value['relation_changes'], change)
        self.array(path + '.relation_contributions', value['relation_contributions'], contribution)
        self.origin(path + '.origin', value['origin'])

    def limits(self, path, value):
        self.n(path + '.schema_version', value['schema_version'], 4)
        self.source(path + '.source', value['source'])
        for name in ['max_type_declarations', 'max_roles_per_type', 'max_facts', 'max_endpoints_per_fact', 'max_attributes_per_fact', 'max_effects_per_settlement']:
            self.n(path + '.' + name, value[name], 4)

    def definition(self, path, value):
        self.n(path + '.key.type_id', value['key']['type_id'], 8)
        self.n(path + '.key.version', value['key']['version'], 8)
        self.text(path + '.meaning', bytes.fromhex(value['meaning_hex']))
        self.source(path + '.source', value['source'])
        self.n(path + '.allow_entity_across_roles', value['allow_entity_across_roles'], 1)

        def role(p, v):
            self.n(p + '.role_id', v['role_id'], 8)
            self.text(p + '.meaning', bytes.fromhex(v['meaning_hex']))
            self.n(p + '.min_count', v['min_count'], 4)
            self.n(p + '.max_count', v['max_count'], 4)
            self.n(p + '.unique', v['unique'], 1)

        def attribute(p, v):
            self.n(p + '.attribute_id', v['attribute_id'], 4)
            self.n(p + '.kind', v['kind'], 1)
            self.n(p + '.required', v['required'], 1)
            self.text(p + '.meaning', bytes.fromhex(v['meaning_hex']))
            self.text(p + '.unit', bytes.fromhex(v['unit_hex']))
        self.array(path + '.roles', value['roles'], role)
        self.array(path + '.attributes', value['attributes'], attribute)

    def options(self, path, value):
        self.limits(path + '.limits', value['limits'])
        self.array(path + '.types', value['types'], self.definition)

    def settlement(self, path, value):
        self.address(path + '.address', value['address'])
        self.n(path + '.revision', value['revision'], 8)
        self.s(path + '.time', value['time'])
        self.n(path + '.action_id', value['action_id'], 8)
        self.n(path + '.rule_id', value['rule_id'], 8)

    def fact(self, path, value):
        self.n(path + '.identity', value['identity'], 8)
        spec = value['spec']
        self.n(path + '.spec.type.type_id', spec['type']['type_id'], 8)
        self.n(path + '.spec.type.version', spec['type']['version'], 8)

        def endpoint(p, v):
            self.n(p + '.role_id', v['role_id'], 8)
            self.n(p + '.entity', v['entity'], 8)

        def attribute(p, v):
            self.n(p + '.attribute_id', v['attribute_id'], 4)
            self.prop(p + '.value', v['value'])
        self.array(path + '.spec.endpoints', spec['endpoints'], endpoint)
        self.array(path + '.spec.attributes', spec['attributes'], attribute)
        self.s(path + '.spec.begin', spec['begin'])
        self.optional(path + '.spec.planned_end', spec['planned_end'], self.s)
        self.settlement(path + '.created', value['created'])
        self.optional(path + '.closed', value['closed'], self.settlement)

def checkpoint(cp):
    w = Writer()
    w.n('profile', cp['profile'], 1)
    w.address('address', cp['address'])
    w.n('time_domain', cp['time_domain'], 4)
    for name in ['definition_version', 'time_domain_version', 'revision']:
        w.n(name, cp[name], 8)
    w.s('time', cp['time'])
    for name in ['next_identity', 'next_action_id', 'next_event_id']:
        w.n(name, cp[name], 8)

    def entity(p, v):
        w.n(p + '.identity', v['identity'], 8)

        def field(q, f):
            w.n(q + '.field_id', f['field_id'], 4)
            w.prop(q + '.value', f['value'])
        w.array(p + '.fields', v['fields'], field)

    def action(p, v):
        w.n(p + '.action_id', v['action_id'], 8)
        w.request(p + '.request', v['request'])
        w.phase(p, v)
        w.array(p + '.phases', v['phases'], w.phase)

    def active(p, v):
        w.n(p + '.action_id', v['action_id'], 8)
        w.request(p + '.request', v['request'])
        w.n(p + '.state', v['state'], 1)
        w.n(p + '.started_revision', v['started_revision'], 8)
        w.s(p + '.started_time', v['started_time'])

        def mutation(q, m):
            w.n(q + '.entity', m['entity'], 8)
            w.n(q + '.field_id', m['field_id'], 4)
            w.n(q + '.operation', m['operation'], 1)
            w.prop(q + '.value', m['value'])
        w.array(p + '.reservations', v['reservations'], mutation)

    def cached(p, v):
        w.n(p + '.request_id', v['request_id'], 8)
        w.n(p + '.kind', v['kind'], 1)
        w.request(p + '.request', v['request'])
        w.receipt(p + '.receipt', v['receipt'])

    def event(p, v):
        w.n(p + '.event_id', v['event_id'], 8)
        w.n(p + '.kind', v['kind'], 1)
        w.address(p + '.address', v['address'])
        w.n(p + '.revision', v['revision'], 8)
        w.s(p + '.time', v['time'])
        for name in ['action_id', 'rule_id']:
            w.n(p + '.' + name, v[name], 8)
        for name in ['mutation_count', 'reaction_rounds', 'derived_event_count']:
            w.n(p + '.' + name, v[name], 4)
    for name, emit in [('entities', entity), ('actions', action), ('active_actions', active), ('receipts', cached), ('events', event)]:
        w.array(name, cp[name], emit)

    def entity_ext(p, v):
        w.n(p + '.identity', v['identity'], 8)
        w.origin(p + '.born', v['born'])

    def action_ext(p, v):
        w.n(p + '.action_id', v['action_id'], 8)
        w.metadata(p, v)

        def phase_ext(q, phase):
            w.n(q + '.revision', phase['revision'], 8)
            w.metadata(q, phase)
        w.array(p + '.phases', v['phases'], phase_ext)

    def active_ext(p, v):
        w.n(p + '.action_id', v['action_id'], 8)
        w.source(p + '.rule_source', v['rule_source'])
        w.origin(p + '.start_origin', v['start_origin'])

    def cached_ext(p, v):
        w.n(p + '.request_id', v['request_id'], 8)
        w.metadata(p + '.receipt', v['receipt'])

    def event_ext(p, v):
        w.n(p + '.event_id', v['event_id'], 8)
        w.n(p + '.entity_identity', v['entity_identity'], 8)
        w.n(p + '.relation_effect_count', v['relation_effect_count'], 4)
        w.origin(p + '.origin', v['origin'])
    for name, emit in [('entities', entity_ext), ('actions', action_ext), ('active_actions', active_ext), ('receipts', cached_ext), ('events', event_ext)]:
        w.array('extension.' + name, cp[name], emit)
    relations = cp['relations']
    w.n('relations.presence', 1, 1)
    w.options('relations.options', relations['options'])
    w.n('relations.next_relation_id', relations['next_relation_id'], 8)
    w.array('relations.facts', relations['facts'], w.fact)
    branch = cp['branch']
    require(not branch['forks'], 'fixture unexpectedly has forks')
    w.n('branch.presence', 1, 1)
    w.n('branch.proof_version', branch['proof_version'], 4)
    w.address('branch.root_address', branch['root_address'])
    w.array('branch.forks', branch['forks'], lambda p, v: None)
    return frame_writer(w, 0x31434C57, cp['schema_version'])

def frame_writer(payload, magic, schema):
    w = Writer()
    w.n('header.magic', magic, 4)
    w.n('header.schema_version', schema, 4)
    w.n('header.payload_bytes', len(payload.data), 8)
    w.n('header.fnv1a64', fnv(payload.data), 8)
    w.data.extend(payload.data)
    w.offsets.extend(({**row, 'begin': row['begin'] + 24, 'end': row['end'] + 24} for row in payload.offsets))
    return w

def journal(cp, document):
    return struct.pack('<IIQQQ', 0x314A4C57, 3, cp['revision'], len(document), fnv(document)) + document

def verify_offsets(w):
    at = 0
    for row in w.offsets:
        require(row['begin'] == at and row['end'] - row['begin'] == row['bytes'], 'offset coverage differs: ' + row['path'])
        require(bytes(w.data[row['begin']:row['end']]).hex() == row['hex'], 'field bytes differ')
        at = row['end']
    require(at == len(w.data), 'offset coverage incomplete')
    require(int.from_bytes(w.data[8:16], 'little') == len(w.data) - 24, 'header length differs')
    require(int.from_bytes(w.data[16:24], 'little') == fnv(w.data[24:]), 'header FNV differs')


class PlanWriter(Writer):

    def __init__(self):
        super().__init__()
        self.entries = 0
        self.segments = []

    def array(self, path, values, emit):
        self.entries += len(values)
        super().array(path, values, emit)

    def segment(self, name, begin):
        self.segments.append({'name': name, 'begin': begin, 'end': len(self.data), 'bytes': len(self.data) - begin})

    def named(self, path, name):
        self.n(path + '.naming_version', 1, 4)
        self.text(path + '.scope', 's')
        self.text(path + '.name', name)

    def reference(self, path, name):
        self.named(path + '.key', name)
        self.n(path + '.version', 1, 8)
        self.raw(path + '.spec_sha256', hashlib.sha256(('schema2-codec:' + name + '@1').encode('ascii')).digest(), 'sha256')

    def identity(self, path, identity):
        for name in ['world_id', 'branch_id', 'value']:
            self.n(path + '.' + name, identity[name], 8)

    def field(self, path, field_id):
        self.identity(path + '.entity', {'world_id': 1201, 'branch_id': 4, 'value': 41})
        self.n(path + '.field_id', field_id, 4)

    def context(self, path, checkpoint):
        self.n(path + '.schema_version', checkpoint['schema_version'], 4)
        self.n(path + '.profile', checkpoint['profile'], 1)
        self.address(path + '.address', checkpoint['address'])
        self.n(path + '.time_domain', checkpoint['time_domain'], 4)
        for name in ['definition_version', 'time_domain_version', 'revision']:
            self.n(path + '.' + name, checkpoint[name], 8)
        self.s(path + '.time', checkpoint['time'])

    def bytes_binding(self, path, raw):
        for name in ['checkpoint', 'complete_prefix', 'actual']:
            self.n(path + '.' + name + '_bytes', len(raw), 8)
            self.raw(path + '.' + name + '_sha256', hashlib.sha256(raw).digest(), 'sha256')

    def frame_binding(self, path, checkpoint, raw, frame):
        for name, value, width in [('begin', 0, 8), ('end', len(frame), 8), ('schema_version', 3, 4), ('revision', checkpoint['revision'], 8), ('frame_bytes', len(frame), 8)]:
            self.n(path + '.' + name, value, width)
        self.raw(path + '.frame_sha256', hashlib.sha256(frame).digest(), 'sha256')
        self.n(path + '.checkpoint_bytes', len(raw), 8)
        self.raw(path + '.checkpoint_sha256', hashlib.sha256(raw).digest(), 'sha256')

    def probe(self, path, scenario, target, byte_rows):
        self.n(path + '.probe_schema', scenario['probe_schema'], 4)
        self.n(path + '.scenario', scenario['scenario'], 1)
        self.identity(path + '.action', scenario['action'])
        self.n(path + '.rule_id', scenario['rule_id'], 8)
        self.source(path + '.rule_source', scenario['rule_source'])
        base = byte_rows['target-first']
        self.n(path + '.base_checkpoint_bytes', len(base), 8)
        self.raw(path + '.base_checkpoint_sha256', hashlib.sha256(base).digest(), 'sha256')

        def step(p, value):
            index = scenario['steps'].index(value) + 1
            self.n(p + '.requested_state', value['requested_state'], 1)
            self.optional(p + '.requested_time', value['requested_time'], self.s)
            self.entries += 1
            self.receipt(p + '.receipt', value['receipt'])
            self.metadata(p + '.receipt', value['receipt'])
            checkpoint = value['after_checkpoint']
            self.context(p + '.after.context', checkpoint)
            raw = byte_rows['scenario-' + str(scenario['scenario']) + '-step-' + str(index)]
            self.n(p + '.after.checkpoint_bytes', len(raw), 8)
            self.raw(p + '.after.checkpoint_sha256', hashlib.sha256(raw).digest(), 'sha256')
        self.array(path + '.steps', scenario['steps'], step)

def full_plan(case, byte_rows):
    w = PlanWriter()
    start = len(w.data)
    w.n('schema_version', 2, 4)
    w.named('key', 'p')
    w.n('version', 1, 8)
    w.segment('P1', start)
    start = len(w.data)
    w.n('strategy', 2, 1)
    w.named('source_key', 'a')
    w.context('source_context', case['source_checkpoint'])
    w.bytes_binding('source_bytes', byte_rows['source'])
    w.segment('P2', start)
    start = len(w.data)
    w.named('target_key', 'z')
    w.context('target_context', case['target_checkpoint'])
    w.segment('P3', start)
    start = len(w.data)
    w.n('relation_options_policy', 2, 1)
    w.n('time_policy', 1, 1)
    w.segment('P4', start)
    start = len(w.data)
    require(case['source_dispatch']['schema_version'] == case['target_dispatch']['schema_version'] == 1, 'dispatch schemas differ')
    w.n('dispatch_policy_schema', 1, 4)
    w.n('source_dispatch', case['source_dispatch']['action'], 1)
    w.n('target_dispatch', case['target_dispatch']['action'], 1)
    w.segment('P5', start)
    start = len(w.data)
    w.options('source_options', case['source_checkpoint']['relations']['options'])
    w.options('target_options', case['target_checkpoint']['relations']['options'])
    w.segment('P6', start)
    start = len(w.data)
    w.reference('converter', 'c')
    w.segment('P7', start)
    start = len(w.data)

    def entity(p, v):
        w.identity(p + '.source', v)
        w.identity(p + '.target', v)
        w.n(p + '.policy', 1, 1)
    w.array('entities', [{'world_id': 1201, 'branch_id': 4, 'value': 41}], entity)
    w.segment('P8', start)
    start = len(w.data)

    def field(p, value):
        w.n(p + '.operation', 1, 1)
        w.optional(p + '.source', value['field_id'], w.field)
        w.optional(p + '.target', value['field_id'], w.field)
        w.optional(p + '.source_value', value['value'], w.prop)
        w.optional(p + '.target_value', value['value'], w.prop)
        w.text(p + '.meaning_before', 'm')
        w.text(p + '.meaning_after', 'm')
        w.text(p + '.unit_before', '')
        w.text(p + '.unit_after', '')
        w.n(p + '.converter.presence', 0, 1)
        w.n(p + '.conversion_policy', 0, 1)
        w.n(p + '.inverse_converter.presence', 0, 1)
    w.array('fields', case['source_checkpoint']['entities'][0]['fields'], field)
    w.segment('P9', start)
    start = len(w.data)
    w.array('losses', [], lambda p, v: None)
    w.segment('P10', start)
    start = len(w.data)
    active = case['source_checkpoint']['active_actions'][0]

    def old_rule(p, value):
        w.n(p + '.rule_id', value['request']['rule_id'], 8)
        w.source(p + '.source', value['rule_source'])
        w.n(p + '.retention_policy', 1, 1)
    w.array('old_rules', [active], old_rule)
    w.segment('P11', start)
    start = len(w.data)

    def pending(p, value):
        w.identity(p + '.action', {**value['start_origin']['address'], 'value': value['action_id']})
        w.n(p + '.state', value['state'], 1)
        w.n(p + '.started_revision', value['started_revision'], 8)
        w.s(p + '.started_time', value['started_time'])
        w.source(p + '.rule_source', value['rule_source'])
        w.n(p + '.reservation_policy', 1, 1)
        w.n(p + '.request_scope_policy', 1, 1)
    w.array('pending', [active], pending)
    w.segment('P12', start)
    start = len(w.data)

    def default(p, value):
        w.n(p + '.rule_id', value['rule_id'], 8)
        w.source(p + '.source', value['source'])
    w.array('target_defaults', case['target_defaults'], default)
    w.segment('P13', start)
    start = len(w.data)

    def exact(p, value):
        w.identity(p + '.action', value['action'])
        default(p, value)
        w.n(p + '.policy', value['policy'], 1)
    w.array('exact_active_policies', case['exact_active_policies'], exact)
    w.segment('P14', start)
    start = len(w.data)
    w.array('manual_items', [], lambda p, v: None)
    w.segment('P15', start)
    start = len(w.data)
    w.n('supplement_presence', 0, 1)
    w.segment('P16', start)
    start = len(w.data)
    w.n('recovery_kind', 1, 1)
    w.reference('recovery', 'r')
    w.n('retain_source', 1, 1)
    w.segment('P17', start)
    start = len(w.data)
    specs = [{'kind': 1, 'boundary': 2, 'comparison': 1, 'state': 1}, {'kind': 3, 'boundary': 1, 'comparison': 3, 'state': 2}, {'kind': 3, 'boundary': 2, 'comparison': 3, 'state': 2 if case['include_query2'] else 1}, {'kind': 4, 'boundary': 2, 'comparison': 4, 'state': 1}, {'kind': 5, 'boundary': 3, 'comparison': 5, 'state': 1}]
    specs += [{'kind': 6, 'boundary': 2, 'comparison': 6, 'state': 1, 'scenario': scenario} for scenario in case['scenarios']]
    if case['include_query2']:
        specs.append({'kind': 2, 'boundary': 3, 'comparison': 2, 'state': 1})
    query_segments = []

    def query(p, value):
        begin = len(w.data)
        number = specs.index(value) + 1
        w.n(p + '.kind', value['kind'], 1)
        w.reference(p + '.reference', 'q' + str(number).zfill(2))
        w.n(p + '.boundary', value['boundary'], 1)
        w.n(p + '.comparison', value['comparison'], 1)
        if value['kind'] == 1:
            w.field(p + '.field', 0)
        elif value['kind'] == 3:
            w.n(p + '.type.type_id', 100, 8)
            w.n(p + '.type.version', 2, 8)
        w.n(p + '.expected_state', value['state'], 1)
        if value['kind'] == 1:
            w.prop(p + '.expected', {'kind': 2, 'value': 14})
        elif value['kind'] == 3 and value['state'] == 1:
            w.entries += 1
            w.definition(p + '.expected', case['target_checkpoint']['relations']['options']['types'][1])
        elif value['kind'] == 4:
            w.limits(p + '.expected', case['target_checkpoint']['relations']['options']['limits'])
        elif value['kind'] in [2, 5]:
            w.n(p + '.expected', 1, 1)
        elif value['kind'] == 6:
            w.probe(p + '.expected', value['scenario'], case['target_checkpoint'], byte_rows)
        query_segments.append({'number': number, 'kind': value['kind'], 'begin': begin, 'end': len(w.data), 'bytes': len(w.data) - begin})
    w.array('queries', specs, query)
    w.segment('P18', start)
    require(len(w.data) == case['expected_plan_bytes'], 'independent plan length differs')
    require(w.entries == case['expected_aggregate_entries'], 'aggregate plan count differs')
    require([v['bytes'] for v in query_segments] == ([105, 84, 84, 121, 69, 482, 802, 490, 69] if case['include_query2'] else [105, 84, 251, 121, 69, 482, 802, 490]), 'query fixed lengths differ')
    return (w, query_segments)

def full_link(case, plan_bytes, byte_rows, target_journal):
    w = PlanWriter()
    w.named('source.key', 'a')
    w.n('source.kind', 1, 1)
    w.n('source.input_origin_policy', 1, 1)
    w.context('source.context', case['source_checkpoint'])
    w.bytes_binding('source.bytes', byte_rows['source'])
    w.n('source.journal_presence', 0, 1)
    w.named('target.key', 'z')
    w.context('target.context', case['target_checkpoint'])
    w.frame_binding('target.first', case['target_checkpoint'], byte_rows['target-first'], target_journal)
    w.n('plan.bytes', len(plan_bytes), 8)
    w.raw('plan.sha256', hashlib.sha256(plan_bytes).digest(), 'sha256')
    require(len(w.data) == 429, 'WLM prefix width differs')
    w.raw('plan.raw', plan_bytes, 'plan_block')
    result = frame_writer(w, 0x314D4C57, 2)
    verify_offsets(result)
    require(len(result.data) == case['expected_wlm_bytes'], 'WLM width differs')
    return result


def source(version=1):
    return {'id_hex': '61', 'version': version, 'content_fingerprint': version}

def limits(version=1, max_types=1):
    return {'schema_version': 1, 'source': {'id_hex': '4c', 'version': version, 'content_fingerprint': version}, 'max_type_declarations': max_types, 'max_roles_per_type': 1, 'max_facts': 1, 'max_endpoints_per_fact': 1, 'max_attributes_per_fact': 1, 'max_effects_per_settlement': 1}

def declaration(version=1, attribute=False):
    return {'key': {'type_id': 1, 'version': version}, 'meaning_hex': '61', 'source': source(version), 'allow_entity_across_roles': False, 'roles': [{'role_id': 1, 'meaning_hex': '61', 'min_count': 1, 'max_count': 1, 'unique': False}], 'attributes': [{'attribute_id': 1, 'kind': 1, 'required': False, 'meaning_hex': '61', 'unit_hex': ''}] if attribute else []}

def minimum_checkpoint(index, options, definition_version):
    address = {'world_id': 1301 + index, 'branch_id': 1 + index}
    return {'schema_version': 3, 'profile': 2, 'address': address, 'time_domain': 9, 'definition_version': definition_version, 'time_domain_version': 3, 'revision': 0, 'time': -17, 'next_identity': 1, 'next_action_id': 1, 'next_event_id': 1, 'entities': [], 'actions': [], 'active_actions': [], 'receipts': [], 'events': [], 'relations': {'options': options, 'next_relation_id': 1, 'facts': []}, 'branch': {'proof_version': 1, 'root_address': address, 'forks': []}}

def minimum_plan(source_cp, target_cp, source_bytes, dispatch, evolution):
    w = PlanWriter()
    w.n('schema_version', 2, 4)
    w.named('key', 'p')
    w.n('version', 1, 8)
    w.n('strategy', 2, 1)
    w.named('source_key', 'a')
    w.context('source_context', source_cp)
    w.bytes_binding('source_bytes', source_bytes)
    w.named('target_key', 'z')
    w.context('target_context', target_cp)
    w.n('relation_options_policy', 2, 1)
    w.n('time_policy', 1, 1)
    w.n('dispatch_policy_schema', 1, 4)
    w.n('source_dispatch', dispatch, 1)
    w.n('target_dispatch', 2, 1)
    w.options('source_options', source_cp['relations']['options'])
    w.options('target_options', target_cp['relations']['options'])
    w.reference('converter', 'c')
    for name in ['entities', 'fields', 'losses', 'old_rules', 'pending', 'target_defaults', 'exact_active_policies', 'manual_items']:
        w.array(name, [], lambda p, v: None)
    w.n('supplement_presence', 0, 1)
    w.n('recovery_kind', 1, 1)
    w.reference('recovery', 'r')
    w.n('retain_source', 1, 1)
    query_specs = [{'kind': 3, 'boundary': 1, 'comparison': 3, 'state': 2, 'name': 'v'}, {'kind': 3, 'boundary': 2, 'comparison': 3, 'state': 1, 'name': 'w'}, {'kind': 4, 'boundary': 2, 'comparison': 4, 'state': 1, 'name': 'x'}, {'kind': 5, 'boundary': 3, 'comparison': 5, 'state': 1, 'name': 'y'}] if evolution else [{'kind': 5, 'boundary': 3, 'comparison': 5, 'state': 1, 'name': 'q'}]
    query_lengths = []

    def query(path, value):
        begin = len(w.data)
        kind = value['kind']
        w.n(path + '.kind', kind, 1)
        w.reference(path + '.reference', value['name'])
        w.n(path + '.boundary', value['boundary'], 1)
        w.n(path + '.comparison', value['comparison'], 1)
        if kind == 3:
            w.n(path + '.type.type_id', 1, 8)
            w.n(path + '.type.version', 2, 8)
        w.n(path + '.expected_state', value['state'], 1)
        if kind == 3 and value['state'] == 1:
            w.entries += 1
            w.definition(path + '.expected', target_cp['relations']['options']['types'][1])
        elif kind == 4:
            w.limits(path + '.expected', target_cp['relations']['options']['limits'])
        elif kind == 5:
            w.n(path + '.expected', 1, 1)
        query_lengths.append(len(w.data) - begin)
    w.array('queries', query_specs, query)
    return (w, query_lengths)

def minimum_link(source_cp, target_cp, source_bytes, target_bytes, plan_bytes):
    w = PlanWriter()
    w.named('source.key', 'a')
    w.n('source.kind', 1, 1)
    w.n('source.input_origin_policy', 1, 1)
    w.context('source.context', source_cp)
    w.bytes_binding('source.bytes', source_bytes)
    w.n('source.journal_presence', 0, 1)
    w.named('target.key', 'z')
    w.context('target.context', target_cp)
    target_journal = journal(target_cp, target_bytes)
    w.frame_binding('target.first', target_cp, target_bytes, target_journal)
    w.n('plan.bytes', len(plan_bytes), 8)
    w.raw('plan.sha256', hashlib.sha256(plan_bytes).digest(), 'sha256')
    require(len(w.data) == 429, 'WLM prefix width differs')
    w.raw('plan.raw', plan_bytes, 'plan_block')
    result = frame_writer(w, 0x314D4C57, 2)
    verify_offsets(result)
    return (result, target_journal)


def envelope(prefix, plan, schema=2):
    payload = prefix + struct.pack('<Q', len(plan)) + hashlib.sha256(plan).digest() + plan
    return struct.pack('<IIQQ', 0x314D4C57, schema, len(payload), fnv(payload)) + payload


def controls(accepted):
    rows = []

    def load_ref(raw):
        return raw

    def save(name, raw):
        return raw
    for case in accepted['cases']:
        raw = load_ref(case['plan'])
        wlm = load_ref(case['wlm'])
        offsets = json.loads(load_ref(case['plan_offsets']))
        index = {row['path']: row for row in offsets}
        prefix = wlm[24:413]
        require(len(prefix) == 389 and envelope(prefix, raw) == wlm, 'original complete envelope differs')
        require(len(index) == len(offsets), 'duplicate offset path')

        def mutation(name, path, value, category, invariant):
            row = index[path]
            width = row['end'] - row['begin']
            replacement = value.to_bytes(width, 'little')
            require(replacement != raw[row['begin']:row['end']], 'mutation did not change field')
            changed = raw[:row['begin']] + replacement + raw[row['end']:]
            rows.append({'case': case['name'], 'name': name, 'expected_category': category, 'target_stage': 'plan_and_link_codec', 'invariant': invariant, 'mutation': {'path': path, 'begin': row['begin'], 'end': row['end'], 'before_hex': row['hex'], 'after_hex': replacement.hex()}, 'plan': save(case['name'] + '-' + name + '.plan', changed), 'wlm': save(case['name'] + '-' + name + '.wlm', envelope(prefix, changed)), 'outer_checksum_recomputed': True, 'inner_plan_sha_recomputed': True, 'actual_project_result': 'not_executed'})
        specs = [('unknown-plan-schema', 'schema_version', 3, 'VERSION', 'supported plan schemas are1/2'), ('wrong-plan-strategy', 'strategy', 1, 'VERSION', 'plan2 requires strategy2'), ('wrong-options-policy', 'relation_options_policy', 1, 'VERSION', 'schema2 policy is2'), ('unknown-dispatch-schema', 'dispatch_policy_schema', 2, 'VERSION', 'dispatch schema1'), ('dispatch-downgrade', 'target_dispatch', 1, 'INVALID', 'allowed pairs are1to2 and2to2'), ('huge-source-type-count', 'source_options.types.count', (1 << 64) - 1, 'CAPACITY_EXCEEDED', 'one shared100000 entry budget before allocation'), ('huge-source-text', 'source_options.limits.source.id.bytes', (1 << 64) - 1, 'CAPACITY_EXCEEDED', 'single text and remaining payload budgets before copy'), ('huge-query-count', 'queries.count', (1 << 64) - 1, 'CAPACITY_EXCEEDED', 'shared query and nested entry budget'), ('zero-default-rule', 'target_defaults[0].rule_id', 0, 'INVALID', 'nonzero exact default RuleId'), ('wrong-active-origin', 'exact_active_policies[0].action.branch_id', 5, 'INVALID', 'exact active and pending strong keys cover one another'), ('unknown-probe-schema', 'queries[5].expected.probe_schema', 2, 'VERSION', 'probe schema1'), ('unknown-probe-scenario', 'queries[5].expected.scenario', 4, 'INVALID', 'closed three scenarios'), ('duplicate-probe-scenario', 'queries[7].expected.scenario', 1, 'INVALID', 'one CONTINUE COMPLETE CANCEL per active'), ('wrong-probe-comparison', 'queries[5].comparison', 1, 'INVALID', 'kind6 pairs with comparison6'), ('absent-probe', 'queries[5].expected_state', 2, 'INVALID', 'kind6 must be PRESENT'), ('unknown-step-state', 'queries[5].expected.steps[0].requested_state', 255, 'INVALID', 'closed step state'), ('failed-probe-receipt', 'queries[5].expected.steps[0].receipt.error_code', 1, 'INVALID', 'expected probe receipt must succeed'), ('wrong-after-version', 'queries[5].expected.steps[0].after.context.definition_version', 2, 'INVALID', 'after context matches target installation'), ('invalid-step-time-presence', 'queries[5].expected.steps[0].requested_time.presence', 2, 'INVALID', 'presence is0/1')]
        for spec_row in specs:
            mutation(*spec_row)
        if case['name'] == 'options-evolution':
            mutation('same-limits-version-changed-content', 'target_options.limits.source.version', 1, 'INVALID', 'same limits id/version preserves complete published content')

            def bounds(prefix_path):
                entries = [r for r in offsets if r['path'].startswith(prefix_path)]
                require(entries, 'missing nested layout')
                return (min((r['begin'] for r in entries)), max((r['end'] for r in entries)))
            for name, left, right, invariant in [('target-type-order', 'target_options.types[0].', 'target_options.types[1].', 'types strictly sorted by full key'), ('target-attribute-order', 'target_options.types[1].attributes[0].', 'target_options.types[1].attributes[1].', 'attribute map strictly sorted'), ('retained-role-order', 'target_options.types[0].roles[0].', 'target_options.types[0].roles[1].', 'retained definition preserves vector order')]:
                a0, a1 = bounds(left)
                b0, b1 = bounds(right)
                require(a1 == b0, 'nonadjacent nested rows')
                changed = raw[:a0] + raw[b0:b1] + raw[a0:a1] + raw[b1:]
                require(changed != raw and len(changed) == len(raw), 'swap control differs')
                rows.append({'case': case['name'], 'name': name, 'expected_category': 'INVALID', 'target_stage': 'plan_and_link_codec', 'invariant': invariant, 'mutation': {'kind': 'adjacent_full_rows_swap', 'first_begin': a0, 'first_end': a1, 'second_begin': b0, 'second_end': b1}, 'plan': save(case['name'] + '-' + name + '.plan', changed), 'wlm': save(case['name'] + '-' + name + '.wlm', envelope(prefix, changed)), 'outer_checksum_recomputed': True, 'inner_plan_sha_recomputed': True, 'actual_project_result': 'not_executed'})
        for schema, name in [(1, 'record1-plan2'), (3, 'unknown-record3')]:
            changed = envelope(prefix, raw, schema)
            rows.append({'case': case['name'], 'name': name, 'expected_category': 'VERSION', 'target_stage': 'link_codec', 'invariant': 'outer and inner schemas form a supported exact pair', 'wlm': save(case['name'] + '-' + name + '.wlm', changed), 'outer_checksum_recomputed': True, 'inner_plan_sha_recomputed': True, 'actual_project_result': 'not_executed'})
        if case['name'] == 'options-equal':
            segments = {s['name']: (s['begin'], s['end']) for s in case['plan_segments']}
            prefix1 = bytearray(raw[:313])
            prefix1[:4] = 1 .to_bytes(4, 'little')
            prefix1[34] = 1
            q01 = case['query_segments'][0]
            q09 = case['query_segments'][-1]
            p7 = segments['P7'][0]
            p12 = segments['P12'][1]
            p15 = segments['P15'][0]
            p17 = segments['P17'][1]
            plan1 = bytes(prefix1) + bytes([1, 1]) + raw[p7:p12] + raw[p15:p17] + struct.pack('<Q', 2) + raw[q01['begin']:q01['end']] + raw[q09['begin']:q09['end']]
            require(len(plan1) == 1055, 'independent schema1 control width differs')
            rows.append({'case': case['name'], 'name': 'schema1-same-options-positive', 'expected_category': 'SUCCESS', 'target_stage': 'plan_and_link_codec', 'invariant': 'old complete query1/2 and same Options CP binding retained', 'plan': save('schema1-same-options-positive.plan', plan1), 'wlm': save('schema1-same-options-positive.wlm', envelope(prefix, plan1, 1)), 'outer_checksum_recomputed': True, 'inner_plan_sha_recomputed': True, 'actual_project_result': 'not_executed'})
            rows.append({'case': case['name'], 'name': 'record2-plan1', 'expected_category': 'VERSION', 'target_stage': 'link_codec', 'invariant': 'record2 cannot contain otherwise valid plan1', 'wlm': save('record2-plan1.wlm', envelope(prefix, plan1, 2)), 'outer_checksum_recomputed': True, 'inner_plan_sha_recomputed': True, 'actual_project_result': 'not_executed'})
    require(len(rows) == 48, 'control inventory differs')
    return rows



def apply_patch(base, operations):
    # 每步补丁保存独立预期字段；所有场景均从目标首检查点展开。
    result = copy.deepcopy(base)
    for operation in operations:
        path = operation['path']
        require(path, 'field patch cannot replace root')
        owner = result
        for key in path[:-1]:
            owner = owner[key]
        owner[path[-1]] = copy.deepcopy(operation['value'])
    return result


def full_cases(fields):
    require(fields['schema_version'] == 1 and len(fields['cases']) == 2, 'field inventory differs')
    result = []
    for metadata in fields['cases']:
        case = copy.deepcopy(metadata)
        case['source_checkpoint'] = copy.deepcopy(fields['source_checkpoint'])
        case['target_checkpoint'] = apply_patch(case['source_checkpoint'], case.pop('target_checkpoint_patch'))
        case['scenarios'] = copy.deepcopy(fields['scenarios'])
        for scene in case['scenarios']:
            for step in scene['steps']:
                step['after_checkpoint'] = apply_patch(case['target_checkpoint'], step.pop('after_checkpoint_patch'))
        result.append(case)
    return result


def generate(fields):
    arrays = {}
    samples = []
    accepted = {'cases': []}
    extras = {}
    for index, case in enumerate(full_cases(fields)):
        checkpoints = [('source', case['source_checkpoint']), ('target-first', case['target_checkpoint'])]
        for scene in case['scenarios']:
            checkpoints.extend(('scenario-' + str(scene['scenario']) + '-step-' + str(i + 1), step['after_checkpoint'])
                               for i, step in enumerate(scene['steps']))
        byte_rows = {}
        for name, value in checkpoints:
            writer = checkpoint(value)
            verify_offsets(writer)
            byte_rows[name] = bytes(writer.data)
            extras[case['name'] + '/' + name + '.wlc'] = bytes(writer.data)
        target_journal = journal(case['target_checkpoint'], byte_rows['target-first'])
        writer, query_segments = full_plan(case, byte_rows)
        linked = full_link(case, bytes(writer.data), byte_rows, target_journal)
        probe_names = [
            'scenario-1-step-1', 'scenario-2-step-1',
            'scenario-2-step-2', 'scenario-3-step-1',
        ]
        row = {'name': case['name'], 'plan': bytes(writer.data), 'link': bytes(linked.data),
               'source': byte_rows['source'], 'target': byte_rows['target-first'], 'journal': target_journal,
               'probes': [byte_rows[name] for name in probe_names],
               'entries': writer.entries, 'queries': len(query_segments)}
        samples.append(row)
        for kind in ['plan', 'link', 'source', 'target', 'journal']:
            arrays['kSample' + str(index) + '_' + kind] = row[kind]
        for probe_index, raw in enumerate(row['probes']):
            arrays['kSample' + str(index) + '_probe' + str(probe_index)] = raw
        accepted['cases'].append({'name': case['name'], 'plan': row['plan'], 'wlm': row['link'],
            'plan_offsets': json.dumps(writer.offsets).encode('utf-8'), 'plan_segments': writer.segments,
            'query_segments': query_segments})
    minimum_specs = [('empty-default', [], 1, False, 709, 1, 288),
        ('empty-exact', [], 2, False, 709, 1, 288),
        ('one-role-default', [declaration()], 1, False, 895, 5, 381),
        ('one-role-exact', [declaration()], 2, False, 895, 5, 381),
        ('one-attribute-default', [declaration(attribute=True)], 1, False, 941, 7, 404),
        ('appended-attribute-and-limits', [declaration()], 1, True, 1410, 14, 381)]
    for index, (name, types, dispatch, evolution, width, entries, cp_width) in enumerate(minimum_specs):
        options = {'limits': limits(max_types=2 if evolution else 1), 'types': copy.deepcopy(types)}
        target_options = copy.deepcopy(options)
        if evolution:
            target_options['limits'] = limits(version=2, max_types=2)
            target_options['types'].append(declaration(version=2, attribute=True))
        source_cp = minimum_checkpoint(index, options, 2)
        target_cp = minimum_checkpoint(index, target_options, 3)
        source_w, target_w = checkpoint(source_cp), checkpoint(target_cp)
        verify_offsets(source_w)
        verify_offsets(target_w)
        source_bytes, target_bytes = bytes(source_w.data), bytes(target_w.data)
        require(len(source_bytes) == cp_width, 'minimum source width differs')
        writer, lengths = minimum_plan(source_cp, target_cp, source_bytes, dispatch, evolution)
        require(len(writer.data) == width and writer.entries == entries, 'minimum plan arithmetic differs')
        require(lengths == ([82, 198, 119, 67] if evolution else [67]), 'minimum query widths differ')
        linked, target_journal = minimum_link(source_cp, target_cp, source_bytes, target_bytes, bytes(writer.data))
        require(len(linked.data) == 453 + width, 'minimum WLM width differs')
        row = {'name': name, 'plan': bytes(writer.data), 'link': bytes(linked.data), 'source': source_bytes,
               'target': target_bytes, 'journal': target_journal, 'entries': entries, 'queries': len(lengths)}
        samples.append(row)
        for kind in ['plan', 'link', 'source', 'target', 'journal']:
            arrays['kSample' + str(index + 2) + '_' + kind] = row[kind]
    corpus = controls(accepted)
    for index, case in enumerate(corpus):
        for kind in ['plan', 'wlm']:
            if kind in case:
                arrays['kCase' + str(index) + '_' + kind] = case[kind]
        verify_envelope(case['wlm'])
    require(len(samples) == 8 and len(arrays) == 139, 'array inventory differs')
    require(sum(case['expected_category'] != 'SUCCESS' for case in corpus) == 47, 'negative inventory differs')
    return arrays, samples, corpus, extras


def verify_envelope(raw):
    magic, schema, size, checksum = struct.unpack('<IIQQ', raw[:24])
    require(magic == 0x314D4C57 and schema in [1, 2, 3], 'control envelope header differs')
    require(size == len(raw) - 24 and checksum == fnv(raw[24:]), 'control envelope length/FNV differs')
    plan_size = int.from_bytes(raw[413:421], 'little')
    require(plan_size == len(raw) - 453, 'control inner plan length differs')
    require(raw[421:453] == hashlib.sha256(raw[453:]).digest(), 'control inner SHA differs')


def array_lines(name, raw):
    lines = ['inline constexpr u8 ' + name + '[] = {']
    lines.extend('    ' + ', '.join('0x' + format(byte, '02x') for byte in raw[offset:offset + 24]) + ','
                 for offset in range(0, len(raw), 24))
    return lines + ['};', '']


def headers(samples, corpus):
    prefix = ['#pragma once', '', '#include <worldloom/kernel/world_migration.hpp>', '#include <array>', '#include <span>',
              '#include <string_view>', '']
    golden = prefix + ['namespace worldloom::tests::world_migration_schema2_golden {', 'using namespace kernel;', '']
    rows = []
    for index, sample in enumerate(samples):
        names = []
        for kind in ['plan', 'link', 'source', 'target', 'journal']:
            name = 'kSample' + str(index) + '_' + kind
            names.append(name)
            golden.extend(array_lines(name, sample[kind]))
        probe_names = []
        for probe_index, raw in enumerate(sample.get('probes', [])):
            name = 'kSample' + str(index) + '_probe' + str(probe_index)
            probe_names.append(name)
            golden.extend(array_lines(name, raw))
        rows.append('    {"' + sample['name'] + '", ' + ', '.join(names) + ', {' + ', '.join(probe_names) + '}, ' + str(sample['entries'])
                    + ', ' + str(sample['queries']) + '},')
    golden.extend(['struct Sample {', '    std::string_view name;',
        '    std::span<const u8> plan, link, source, target, journal;',
        '    std::array<std::span<const u8>, 4> probe_checkpoints;',
        '    u64 entries, queries;', '};',
        'inline constexpr Sample samples[] = {', *rows, '};',
        '} // namespace worldloom::tests::world_migration_schema2_golden', ''])
    invalid = prefix + ['namespace worldloom::tests::world_migration_schema2_invalid {', 'using namespace kernel;', '']
    rows = []
    for index, case in enumerate(corpus):
        names = []
        for kind in ['plan', 'wlm']:
            if kind not in case:
                names.append('{}')
                continue
            name = 'kCase' + str(index) + '_' + kind
            names.append(name)
            invalid.extend(array_lines(name, case[kind]))
        code = 'SUCCESS' if case['expected_category'] == 'SUCCESS' else 'ERR_WORLD_MIGRATION_' + case['expected_category']
        rows.append('    {"' + case['case'] + '/' + case['name'] + '", ' + ', '.join(names)
                    + ', ErrorCode::' + code + '},')
    invalid.extend(['struct Case {', '    std::string_view name;', '    std::span<const u8> plan, link;',
        '    ErrorCode expected;', '};', 'inline constexpr Case cases[] = {', *rows, '};',
        '} // namespace worldloom::tests::world_migration_schema2_invalid', ''])
    return {'world_migration_schema2_golden.hpp': ('\n'.join(golden)).encode('utf-8'),
            'world_migration_schema2_invalid.hpp': ('\n'.join(invalid)).encode('utf-8')}


def formal_arrays(path):
    result = {}
    pattern = r'inline constexpr u8 (\w+)\[\] = \{(.*?)\};'
    for name, body in re.findall(pattern, path.read_text(encoding='utf-8'), re.S):
        raw = bytes(int(value, 16) for value in re.findall(r'0x([0-9a-f]{2})', body))
        require(name not in result, 'formal array name differs: ' + name)
        result[name] = raw
    return result


def resolve_new_path(path):
    candidate = path.expanduser()
    if not candidate.is_absolute():
        candidate = Path.cwd() / candidate
    anchor, suffix = candidate, []
    # 严格解析已存在父目录，保留权限错误和符号链接的实际边界。
    while True:
        try:
            anchor.lstat()
            break
        except FileNotFoundError:
            if anchor == anchor.parent:
                raise
            suffix.append(anchor.name)
            anchor = anchor.parent
    return anchor.resolve(strict=True).joinpath(*reversed(suffix)).resolve()


def output_directory(argument):
    root = ROOT.resolve(strict=True)
    candidate = resolve_new_path(Path(argument))
    require(not candidate.is_relative_to(root) and not root.is_relative_to(candidate),
            '临时输出目录必须位于项目外部')
    require(not candidate.exists(), '输出目录已存在')
    return candidate


def main():
    parser = argparse.ArgumentParser(description='按独立字段与线性布局重建并核验 139 份迁移固定数组')
    parser.add_argument('--output-dir', required=True, help='项目外部尚不存在的临时输出目录')
    args = parser.parse_args()
    out = output_directory(args.output_dir)
    formal = [ROOT / 'tests/support/world_migration_schema2_golden.hpp',
              ROOT / 'tests/support/world_migration_schema2_invalid.hpp']
    fields = strict(FIELDS)
    arrays, samples, corpus, extras = generate(fields)
    expected = {}
    for path in formal:
        loaded = formal_arrays(path)
        require(not expected.keys() & loaded.keys(), 'duplicate formal array')
        expected.update(loaded)
    require(arrays.keys() == expected.keys(), 'formal array inventory differs')
    for name, raw in arrays.items():
        require(raw == expected[name], 'independent bytes differ: ' + name)
    out.mkdir(parents=True)
    def save(name, raw):
        path = out / name
        require(path.resolve().is_relative_to(out), 'output path escaped')
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open('xb') as stream:
            stream.write(raw)
    for name, raw in arrays.items():
        save('arrays/' + name + '.bin', raw)
    for name, raw in headers(samples, corpus).items():
        save(name, raw)
    for name, raw in extras.items():
        save('checkpoints/' + name, raw)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
