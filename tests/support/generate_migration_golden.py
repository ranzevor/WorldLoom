from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct


def require(condition, reason="迁移样本结构不匹配"):
    if not condition:
        raise ValueError(reason)


ROOT = Path(__file__).resolve().parents[2]
OUT: Path
HEADER: Path

def resolve_new_path(path: Path) -> Path:
    candidate = path.expanduser()
    if not candidate.is_absolute():
        candidate = Path.cwd() / candidate
    anchor, suffix = candidate, []
    # 已存在父目录必须严格解析；权限错误不能回退为未核实的原路径。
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


def temporary_directory(argument: str, *, must_exist: bool = False) -> Path:
    root = ROOT.resolve(strict=True)
    candidate = (Path(argument).expanduser().resolve(strict=True) if must_exist
                 else resolve_new_path(Path(argument)))
    if candidate.is_relative_to(root) or root.is_relative_to(candidate):
        raise ValueError("临时目录必须位于项目外部")
    if must_exist and not candidate.is_dir():
        raise ValueError("来源目录必须已经存在")
    if not must_exist and candidate.exists():
        raise ValueError("输出目录必须尚不存在")
    return candidate



def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def fnv(data: bytes) -> int:
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return value


def key(name: str, scope: str = 'Golden') -> dict:
    return {'naming_version': 1, 'scope': scope, 'name': name}


def ref(name: str, version: int = 1) -> dict:
    return {'key': key(name, 'Method'), 'version': version,
            'spec_sha256': sha(f'migration specification: {name}@{version}'.encode('ascii'))}


def context(revision: int = 7, target: bool = False) -> dict:
    return {'schema_version': 3, 'profile': 2, 'world_id': 1201, 'branch_id': 4,
            'time_domain': 9, 'definition_version': 3 if target else 2,
            'time_domain_version': 4 if target else 3, 'revision': revision, 'time': -17}


def issued(value: int = 41) -> dict:
    return {'world_id': 1201, 'branch_id': 1, 'value': value}


def selector(field: int) -> dict:
    return {'entity': issued(), 'field_id': field}


def prop(kind: int, value) -> dict:
    return {'kind': kind, 'value': value}


def declaration(seed: int, width: int) -> bytes:
    payload = bytes((seed + 29 * index) & 255 for index in range(width - 24))
    return struct.pack('<IIQQ', 0x31434C57, 3, len(payload), fnv(payload)) + payload


def frame(document: bytes, revision: int) -> bytes:
    return struct.pack('<IIQQQ', 0x314A4C57, 3, revision, len(document), fnv(document)) + document


def frame_binding(document: bytes, revision: int, begin: int = 0) -> dict:
    raw = frame(document, revision)
    return {'begin': begin, 'end': begin + len(raw), 'schema_version': 3, 'revision': revision,
            'frame_bytes': len(raw), 'frame_sha256': sha(raw),
            'checkpoint_bytes': len(document), 'checkpoint_sha256': sha(document)}


def bindings(document: bytes, prefix: bytes | None = None, actual: bytes | None = None) -> dict:
    prefix = document if prefix is None else prefix
    actual = prefix if actual is None else actual
    return {'checkpoint_bytes': len(document), 'checkpoint_sha256': sha(document),
            'complete_prefix_bytes': len(prefix), 'complete_prefix_sha256': sha(prefix),
            'actual_bytes': len(actual), 'actual_sha256': sha(actual)}


RAW_TEXT = '00ffc0af8041'
OLD_SOURCE = {'id_hex': '6f6c6400ff', 'version': 2, 'content_fingerprint': 9001}
NEW_SOURCE = {'id_hex': '6f6c6400ff', 'version': 3, 'content_fingerprint': 9002}


def mapping(operation: int, field: int, before, after, meaning_before: str = '',
            meaning_after: str = '', unit_before: str = '', unit_after: str = '',
            converter=None, policy: int = 0, inverse=None) -> dict:
    return {'operation': operation, 'source': None if operation == 3 else selector(field),
            'target': None if operation == 4 else selector(field), 'source_value': before,
            'target_value': after, 'meaning_before': meaning_before, 'meaning_after': meaning_after,
            'unit_before': unit_before, 'unit_after': unit_after, 'converter': converter,
            'conversion_policy': policy, 'inverse_converter': inverse}


def query(name: str, field: int | None = None, expected=None, boundary: int = 2) -> dict:
    if field is None:
        return {'kind': 2, 'reference': ref(name), 'boundary': 3, 'comparison': 2,
                'expected_state': 1, 'expected': True}
    return {'kind': 1, 'reference': ref(name), 'boundary': boundary, 'comparison': 1,
            'field': selector(field), 'expected_state': 2 if expected is None else 1,
            'expected': expected}


def conversion_plan() -> dict:
    document = declaration(37, 72)
    return {'schema_version': 1, 'key': key('plan-conversion'), 'version': 7, 'strategy': 1,
            'source_key': key('segment-source'), 'source_context': context(),
            'source_bytes': bindings(document), 'target_key': key('segment-target'),
            'target_context': context(target=True), 'converter': ref('count-to-real'),
            'entities': [{'source': issued(), 'target': issued()}],
            'fields': [
                mapping(2, 0, prop(2, 17), prop(4, '4031000000000000'),
                        'count', 'count', 'item', 'item', policy=1, inverse=ref('real-to-count')),
                mapping(2, 1, prop(2, -3), prop(3, 3), 'debt', 'magnitude', 'item', 'item',
                        converter=ref('absolute-value'), policy=2),
                mapping(1, 2, prop(5, RAW_TEXT), prop(5, RAW_TEXT)),
                mapping(1, 3, prop(4, '8000000000000000'), prop(4, '8000000000000000')),
                mapping(1, 4, prop(1, True), prop(1, True)),
                mapping(4, 5, prop(3, (1 << 64) - 1), None, 'legacy marker'),
                mapping(3, 6, None, prop(5, '6e65770080'), meaning_after='new marker'),
            ],
            'losses': [
                {'kind': 2, 'source': selector(1), 'source_value': prop(2, -3),
                 'meaning': 'debt', 'reason': 'sign archived', 'recovery_scope': 1},
                {'kind': 1, 'source': selector(5), 'source_value': prop(3, (1 << 64) - 1),
                 'meaning': 'legacy marker', 'reason': 'field retired', 'recovery_scope': 1},
            ],
            'old_rules': [{'rule_id': 11, 'source': OLD_SOURCE}, {'rule_id': 11, 'source': NEW_SOURCE}],
            'pending': [], 'manual_items': [], 'recovery': ref('archive-read'),
            'queries': [
                query('q01-source', 0, prop(2, 17), 1),
                query('q02-convert', 0, prop(4, '4031000000000000')),
                query('q03-archive', 1, prop(3, 3)),
                query('q04-removed', 5),
                query('q05-added', 6, prop(5, '6e65770080')),
                query('q06-preserved'),
            ]}


def empty_plan() -> dict:
    source_context = context(0)
    return {'schema_version': 1, 'key': key('plan-empty'), 'version': 1, 'strategy': 1,
            'source_key': key('segment-empty-source'), 'source_context': source_context,
            'source_bytes': bindings(declaration(19, 64)), 'target_key': key('segment-empty-target'),
            'target_context': dict(source_context), 'converter': ref('identity'), 'entities': [],
            'fields': [], 'losses': [], 'old_rules': [], 'pending': [], 'manual_items': [],
            'recovery': ref('archive-read'), 'queries': [query('q06-preserved')]}


def active_plan() -> dict:
    plan = conversion_plan()
    first, middle, last = declaration(51, 96), declaration(73, 48), declaration(91, 104)
    prefix = frame(first, 2) + frame(middle, 5) + frame(last, 7)
    plan.update(key=key('plan-active'), source_key=key('segment-active-source'),
                target_key=key('segment-active-target'),
                source_bytes=bindings(last, prefix, prefix + b'WLJ1\x03\x00\x00\x00tail!'))
    plan['pending'] = [{'action': issued(17), 'state': 4, 'started_revision': 4,
                        'started_time': -21, 'rule_source': OLD_SOURCE}]
    plan['manual_items'] = [
        {'key': key('item01-entity'), 'subject_kind': 1, 'subject': issued(), 'reason_kind': 1,
         'reason': 'entity decision', 'responsible_role': key('author', 'Role'), 'decision': None},
        {'key': key('item02-field'), 'subject_kind': 2, 'subject': selector(0), 'reason_kind': 4,
         'reason': 'unit evidence', 'responsible_role': key('author', 'Role'), 'decision': ref('field-decision')},
        {'key': key('item03-action'), 'subject_kind': 3, 'subject': issued(17), 'reason_kind': 3,
         'reason': 'continuation decision', 'responsible_role': key('operator', 'Role'), 'decision': None},
        {'key': key('item04-rule'), 'subject_kind': 4, 'subject': {'rule_id': 11, 'source': OLD_SOURCE},
         'reason_kind': 2, 'reason': 'implementation lookup', 'responsible_role': key('operator', 'Role'),
         'decision': ref('source-decision')},
    ]
    return plan


class Writer:
    def __init__(self):
        self.data = bytearray()
        self.offsets = []

    def raw(self, path: str, raw: bytes, kind: str):
        begin = len(self.data)
        self.data.extend(raw)
        self.offsets.append({'path': path, 'begin': begin, 'end': len(self.data),
                             'bytes': len(raw), 'kind': kind, 'hex': raw.hex()})

    def number(self, path: str, value: int, width: int):
        self.raw(path, struct.pack({1: '<B', 4: '<I', 8: '<Q'}[width], value), f'u{8*width}')

    def signed(self, path: str, value: int):
        self.raw(path, struct.pack('<q', value), 'i64')

    def text(self, path: str, value: str | bytes):
        raw = value.encode('utf-8') if isinstance(value, str) else value
        self.number(path + '.bytes', len(raw), 8)
        self.raw(path + '.data', raw, 'raw_text')

    def digest(self, path: str, value: str):
        self.raw(path, bytes.fromhex(value), 'sha256')

    def named(self, path: str, value: dict):
        self.number(path + '.naming_version', value['naming_version'], 4)
        self.text(path + '.scope', value['scope'])
        self.text(path + '.name', value['name'])

    def reference(self, path: str, value: dict):
        self.named(path + '.key', value['key'])
        self.number(path + '.version', value['version'], 8)
        self.digest(path + '.spec_sha256', value['spec_sha256'])

    def identity(self, path: str, value: dict):
        for field in ['world_id', 'branch_id', 'value']:
            self.number(path + '.' + field, value[field], 8)

    def field(self, path: str, value: dict):
        self.identity(path + '.entity', value['entity'])
        self.number(path + '.field_id', value['field_id'], 4)

    def context(self, path: str, value: dict):
        for field, width in [('schema_version', 4), ('profile', 1), ('world_id', 8), ('branch_id', 8),
                             ('time_domain', 4), ('definition_version', 8), ('time_domain_version', 8),
                             ('revision', 8)]:
            self.number(path + '.' + field, value[field], width)
        self.signed(path + '.time', value['time'])

    def bindings(self, path: str, value: dict):
        for field in ['checkpoint', 'complete_prefix', 'actual']:
            self.number(path + '.' + field + '_bytes', value[field + '_bytes'], 8)
            self.digest(path + '.' + field + '_sha256', value[field + '_sha256'])

    def frame(self, path: str, value: dict):
        for field, width in [('begin', 8), ('end', 8), ('schema_version', 4), ('revision', 8), ('frame_bytes', 8)]:
            self.number(path + '.' + field, value[field], width)
        self.digest(path + '.frame_sha256', value['frame_sha256'])
        self.number(path + '.checkpoint_bytes', value['checkpoint_bytes'], 8)
        self.digest(path + '.checkpoint_sha256', value['checkpoint_sha256'])

    def source(self, path: str, value: dict):
        self.text(path + '.id', bytes.fromhex(value['id_hex']))
        self.number(path + '.version', value['version'], 8)
        self.number(path + '.content_fingerprint', value['content_fingerprint'], 8)

    def rule(self, path: str, value: dict):
        self.number(path + '.rule_id', value['rule_id'], 8)
        self.source(path + '.source', value['source'])

    def prop(self, path: str, value: dict):
        kind = value['kind']
        self.number(path + '.kind', kind, 1)
        if kind == 1:
            self.number(path + '.value', int(value['value']), 1)
        elif kind == 2:
            self.signed(path + '.value', value['value'])
        elif kind == 3:
            self.number(path + '.value', value['value'], 8)
        elif kind == 4:
            self.number(path + '.bits', int(value['value'], 16), 8)
        elif kind == 5:
            self.text(path + '.value', bytes.fromhex(value['value']))
        else:
            raise ValueError(kind)

    def optional(self, path: str, value, emit):
        self.number(path + '.presence', int(value is not None), 1)
        if value is not None:
            emit(path, value)

    def array(self, path: str, values: list, emit):
        self.number(path + '.count', len(values), 8)
        for index, value in enumerate(values):
            emit(f'{path}[{index}]', value)


def write_plan(plan: dict) -> Writer:
    writer = Writer()
    writer.number('schema_version', plan['schema_version'], 4)
    writer.named('key', plan['key'])
    writer.number('version', plan['version'], 8)
    writer.number('strategy', plan['strategy'], 1)
    writer.named('source_key', plan['source_key'])
    writer.context('source_context', plan['source_context'])
    writer.bindings('source_bytes', plan['source_bytes'])
    writer.named('target_key', plan['target_key'])
    writer.context('target_context', plan['target_context'])
    writer.number('relation_options_policy', 1, 1)
    writer.number('time_policy', 1, 1)
    writer.reference('converter', plan['converter'])

    def entity(path, value):
        writer.identity(path + '.source', value['source'])
        writer.identity(path + '.target', value['target'])
        writer.number(path + '.policy', 1, 1)

    def field(path, value):
        writer.number(path + '.operation', value['operation'], 1)
        writer.optional(path + '.source', value['source'], writer.field)
        writer.optional(path + '.target', value['target'], writer.field)
        writer.optional(path + '.source_value', value['source_value'], writer.prop)
        writer.optional(path + '.target_value', value['target_value'], writer.prop)
        for name in ['meaning_before', 'meaning_after', 'unit_before', 'unit_after']:
            writer.text(path + '.' + name, value[name])
        writer.optional(path + '.converter', value['converter'], writer.reference)
        writer.number(path + '.conversion_policy', value['conversion_policy'], 1)
        writer.optional(path + '.inverse_converter', value['inverse_converter'], writer.reference)

    def loss(path, value):
        writer.number(path + '.kind', value['kind'], 1)
        writer.field(path + '.source', value['source'])
        writer.prop(path + '.source_value', value['source_value'])
        writer.text(path + '.meaning', value['meaning'])
        writer.text(path + '.reason', value['reason'])
        writer.number(path + '.recovery_scope', value['recovery_scope'], 1)

    def rule(path, value):
        writer.rule(path, value)
        writer.number(path + '.retention_policy', 1, 1)

    def pending(path, value):
        writer.identity(path + '.action', value['action'])
        writer.number(path + '.state', value['state'], 1)
        writer.number(path + '.started_revision', value['started_revision'], 8)
        writer.signed(path + '.started_time', value['started_time'])
        writer.source(path + '.rule_source', value['rule_source'])
        writer.number(path + '.reservation_policy', 1, 1)
        writer.number(path + '.request_scope_policy', 1, 1)

    def manual(path, value):
        writer.named(path + '.key', value['key'])
        writer.number(path + '.subject_kind', value['subject_kind'], 1)
        {1: writer.identity, 2: writer.field, 3: writer.identity, 4: writer.rule}[value['subject_kind']](
            path + '.subject', value['subject'])
        writer.number(path + '.reason_kind', value['reason_kind'], 1)
        writer.text(path + '.reason', value['reason'])
        writer.named(path + '.responsible_role', value['responsible_role'])
        writer.optional(path + '.decision', value['decision'], writer.reference)

    def query_value(path, value):
        writer.number(path + '.kind', value['kind'], 1)
        writer.reference(path + '.reference', value['reference'])
        writer.number(path + '.boundary', value['boundary'], 1)
        writer.number(path + '.comparison', value['comparison'], 1)
        if value['kind'] == 1:
            writer.field(path + '.field', value['field'])
        writer.number(path + '.expected_state', value['expected_state'], 1)
        if value['kind'] == 2:
            writer.number(path + '.expected', int(value['expected']), 1)
        elif value['expected_state'] == 1:
            writer.prop(path + '.expected', value['expected'])

    writer.array('entities', plan['entities'], entity)
    writer.array('fields', plan['fields'], field)
    writer.array('losses', plan['losses'], loss)
    writer.array('old_rules', plan['old_rules'], rule)
    writer.array('pending', plan['pending'], pending)
    writer.array('manual_items', plan['manual_items'], manual)
    writer.number('supplement_presence', 0, 1)
    writer.number('recovery_kind', 1, 1)
    writer.reference('recovery', plan['recovery'])
    writer.number('retain_source', 1, 1)
    writer.array('queries', plan['queries'], query_value)
    return writer


def link_facts(name: str, plan: dict, plan_bytes: bytes) -> dict:
    journal = None
    if name == 'active_journal':
        first, middle, last = declaration(51, 96), declaration(73, 48), declaration(91, 104)
        journal = {'first': frame_binding(first, 2),
                   'last': frame_binding(last, 7, len(frame(first, 2)) + len(frame(middle, 5))),
                   'complete_frames': 3, 'frame_attempts': 4, 'truncated_tail': True}
    target = declaration(113, 80) if name != 'revision_zero_noop' else declaration(19, 64)
    return {'source_key': plan['source_key'], 'source_kind': 2 if journal else 1,
            'input_origin_policy': 1, 'source_context': plan['source_context'],
            'source_bytes': plan['source_bytes'], 'source_journal': journal,
            'target_key': plan['target_key'], 'target_context': plan['target_context'],
            'target_first': frame_binding(target, plan['target_context']['revision']),
            'plan_bytes': len(plan_bytes), 'plan_sha256': sha(plan_bytes), 'plan': plan}


def write_link(facts: dict, plan: bytes) -> Writer:
    payload = Writer()
    payload.named('source.key', facts['source_key'])
    payload.number('source.kind', facts['source_kind'], 1)
    payload.number('source.input_origin_policy', 1, 1)
    payload.context('source.context', facts['source_context'])
    payload.bindings('source.bytes', facts['source_bytes'])
    journal = facts['source_journal']
    payload.number('source.journal_presence', int(journal is not None), 1)
    if journal:
        payload.frame('source.first', journal['first'])
        payload.frame('source.last', journal['last'])
        payload.number('source.complete_frames', journal['complete_frames'], 8)
        payload.number('source.frame_attempts', journal['frame_attempts'], 8)
        payload.number('source.truncated_tail', int(journal['truncated_tail']), 1)
    payload.named('target.key', facts['target_key'])
    payload.context('target.context', facts['target_context'])
    payload.frame('target.first', facts['target_first'])
    payload.number('plan.bytes', facts['plan_bytes'], 8)
    payload.digest('plan.sha256', facts['plan_sha256'])
    payload.raw('plan.raw', plan, 'plan_block')
    writer = Writer()
    writer.number('header.magic', 0x314D4C57, 4)
    writer.number('header.schema_version', 1, 4)
    writer.number('header.payload_bytes', len(payload.data), 8)
    writer.number('header.fnv1a64', fnv(bytes(payload.data)), 8)
    writer.data.extend(payload.data)
    writer.offsets.extend({**row, 'begin': row['begin'] + 24, 'end': row['end'] + 24}
                          for row in payload.offsets)
    return writer


class Reader:
    def __init__(self, raw: bytes):
        self.raw, self.pos = raw, 0

    def take(self, width: int) -> bytes:
        require(0 <= width <= len(self.raw) - self.pos, "迁移样本结构不匹配")
        begin = self.pos
        self.pos += width
        return self.raw[begin:self.pos]

    def uint(self, width: int) -> int:
        return int.from_bytes(self.take(width), 'little')

    def signed(self) -> int:
        return int.from_bytes(self.take(8), 'little', signed=True)

    def text(self) -> bytes:
        return self.take(self.uint(8))

    def named(self) -> dict:
        return {'naming_version': self.uint(4), 'scope': self.text().decode('ascii'),
                'name': self.text().decode('ascii')}

    def reference(self) -> dict:
        return {'key': self.named(), 'version': self.uint(8), 'spec_sha256': self.take(32).hex()}

    def identity(self) -> dict:
        return dict(zip(['world_id', 'branch_id', 'value'], [self.uint(8) for _ in range(3)]))

    def field(self) -> dict:
        return {'entity': self.identity(), 'field_id': self.uint(4)}

    def context(self) -> dict:
        result = dict(zip(['schema_version', 'profile', 'world_id', 'branch_id', 'time_domain',
                           'definition_version', 'time_domain_version', 'revision'],
                          [self.uint(width) for width in [4, 1, 8, 8, 4, 8, 8, 8]]))
        result['time'] = self.signed()
        return result

    def bindings(self) -> dict:
        result = {}
        for name in ['checkpoint', 'complete_prefix', 'actual']:
            result[name + '_bytes'], result[name + '_sha256'] = self.uint(8), self.take(32).hex()
        return result

    def frame(self) -> dict:
        result = dict(zip(['begin', 'end', 'schema_version', 'revision', 'frame_bytes'],
                          [self.uint(width) for width in [8, 8, 4, 8, 8]]))
        result['frame_sha256'] = self.take(32).hex()
        result['checkpoint_bytes'], result['checkpoint_sha256'] = self.uint(8), self.take(32).hex()
        return result

    def source(self) -> dict:
        return {'id_hex': self.text().hex(), 'version': self.uint(8), 'content_fingerprint': self.uint(8)}

    def rule(self) -> dict:
        return {'rule_id': self.uint(8), 'source': self.source()}

    def prop(self) -> dict:
        kind = self.uint(1)
        if kind == 1:
            value = self.uint(1)
            require(value in (0, 1), "迁移样本结构不匹配")
            value = bool(value)
        elif kind == 2:
            value = self.signed()
        elif kind == 3:
            value = self.uint(8)
        elif kind == 4:
            value = f'{self.uint(8):016x}'
        elif kind == 5:
            value = self.text().hex()
        else:
            raise AssertionError(kind)
        return prop(kind, value)

    def optional(self, read):
        presence = self.uint(1)
        require(presence in (0, 1), "迁移样本结构不匹配")
        return read() if presence else None

    def array(self, read):
        return [read() for _ in range(self.uint(8))]


def read_plan(raw: bytes) -> dict:
    reader = Reader(raw)
    result = {'schema_version': reader.uint(4), 'key': reader.named(), 'version': reader.uint(8),
              'strategy': reader.uint(1), 'source_key': reader.named(), 'source_context': reader.context(),
              'source_bytes': reader.bindings(), 'target_key': reader.named(), 'target_context': reader.context()}
    require(reader.uint(1) == reader.uint(1) == 1, "迁移样本结构不匹配")
    result['converter'] = reader.reference()

    def entity():
        value = {'source': reader.identity(), 'target': reader.identity()}
        require(reader.uint(1) == 1, "迁移样本结构不匹配")
        return value

    def field():
        value = {'operation': reader.uint(1), 'source': reader.optional(reader.field),
                 'target': reader.optional(reader.field), 'source_value': reader.optional(reader.prop),
                 'target_value': reader.optional(reader.prop)}
        for name in ['meaning_before', 'meaning_after', 'unit_before', 'unit_after']:
            value[name] = reader.text().decode('utf-8')
        value['converter'] = reader.optional(reader.reference)
        value['conversion_policy'] = reader.uint(1)
        value['inverse_converter'] = reader.optional(reader.reference)
        return value

    def loss():
        return {'kind': reader.uint(1), 'source': reader.field(), 'source_value': reader.prop(),
                'meaning': reader.text().decode('utf-8'), 'reason': reader.text().decode('utf-8'),
                'recovery_scope': reader.uint(1)}

    def rule():
        value = reader.rule()
        require(reader.uint(1) == 1, "迁移样本结构不匹配")
        return value

    def pending():
        value = {'action': reader.identity(), 'state': reader.uint(1), 'started_revision': reader.uint(8),
                 'started_time': reader.signed(), 'rule_source': reader.source()}
        require(reader.uint(1) == reader.uint(1) == 1, "迁移样本结构不匹配")
        return value

    def manual():
        value = {'key': reader.named(), 'subject_kind': reader.uint(1)}
        value['subject'] = {1: reader.identity, 2: reader.field, 3: reader.identity, 4: reader.rule}[value['subject_kind']]()
        value['reason_kind'] = reader.uint(1)
        value['reason'] = reader.text().decode('utf-8')
        value['responsible_role'] = reader.named()
        value['decision'] = reader.optional(reader.reference)
        return value

    def query_value():
        value = {'kind': reader.uint(1), 'reference': reader.reference(),
                 'boundary': reader.uint(1), 'comparison': reader.uint(1)}
        if value['kind'] == 1:
            value['field'] = reader.field()
        value['expected_state'] = reader.uint(1)
        value['expected'] = bool(reader.uint(1)) if value['kind'] == 2 else (
            reader.prop() if value['expected_state'] == 1 else None)
        return value

    for name, read in [('entities', entity), ('fields', field), ('losses', loss), ('old_rules', rule),
                       ('pending', pending), ('manual_items', manual)]:
        result[name] = reader.array(read)
    require(reader.uint(1) == 0, "迁移样本结构不匹配")
    require(reader.uint(1) == 1, "迁移样本结构不匹配")
    result['recovery'] = reader.reference()
    require(reader.uint(1) == 1, "迁移样本结构不匹配")
    result['queries'] = reader.array(query_value)
    require(reader.pos == len(raw), "迁移样本结构不匹配")
    return result


def read_link(raw: bytes) -> dict:
    reader = Reader(raw)
    require(reader.uint(4) == 0x314D4C57 and reader.uint(4) == 1, "迁移样本结构不匹配")
    width, checksum = reader.uint(8), reader.uint(8)
    require(width == len(raw) - 24 and checksum == fnv(raw[24:]), "迁移样本结构不匹配")
    result = {'source_key': reader.named(), 'source_kind': reader.uint(1),
              'input_origin_policy': reader.uint(1), 'source_context': reader.context(),
              'source_bytes': reader.bindings(), 'source_journal': None}
    presence = reader.uint(1)
    require(presence in (0, 1), "迁移样本结构不匹配")
    if presence:
        result['source_journal'] = {'first': reader.frame(), 'last': reader.frame(),
                                    'complete_frames': reader.uint(8), 'frame_attempts': reader.uint(8),
                                    'truncated_tail': bool(reader.uint(1))}
    result['target_key'], result['target_context'], result['target_first'] = reader.named(), reader.context(), reader.frame()
    result['plan_bytes'], result['plan_sha256'] = reader.uint(8), reader.take(32).hex()
    plan = reader.take(result['plan_bytes'])
    require(sha(plan) == result['plan_sha256'] and reader.pos == len(raw), "迁移样本结构不匹配")
    result['plan'] = read_plan(plan)
    return result


def array_cpp(name: str, raw: bytes) -> str:
    rows = ['    ' + ', '.join(f'0x{x:02x}' for x in raw[i:i+16]) + ',' for i in range(0, len(raw), 16)]
    return f'inline constexpr std::array<u8, {len(raw)}> {name}{{\n' + '\n'.join(rows) + '\n};\n'


EXPECTED_CPP = r'''
inline WorldMigrationNamedKey Key(std::string_view name, std::string_view scope = "Golden") {
    return {1, std::string(scope), std::string(name)};
}

inline void PutLittle(std::vector<u8>& output, u64 value, unsigned width) {
    for (unsigned index = 0; index < width; ++index)
        output.push_back(static_cast<u8>(value >> (index * 8)));
}
inline u64 Fnv1a64(std::span<const u8> bytes) {
    u64 value = 14695981039346656037ull;
    for (const auto byte : bytes) { value ^= byte; value *= 1099511628211ull; }
    return value;
}
inline std::vector<u8> Declaration(unsigned seed, std::size_t width) {
    std::vector<u8> payload;
    payload.reserve(width - 24);
    for (std::size_t index = 0; index < width - 24; ++index)
        payload.push_back(static_cast<u8>((seed + 29 * index) & 255));
    std::vector<u8> document;
    document.reserve(width);
    PutLittle(document, 0x31434C57u, 4); PutLittle(document, 3, 4);
    PutLittle(document, payload.size(), 8); PutLittle(document, Fnv1a64(payload), 8);
    document.insert(document.end(), payload.begin(), payload.end());
    return document;
}
inline std::vector<u8> Frame(std::span<const u8> document, Revision revision) {
    std::vector<u8> frame;
    frame.reserve(32 + document.size());
    PutLittle(frame, 0x314A4C57u, 4); PutLittle(frame, 3, 4); PutLittle(frame, revision, 8);
    PutLittle(frame, document.size(), 8); PutLittle(frame, Fnv1a64(document), 8);
    frame.insert(frame.end(), document.begin(), document.end());
    return frame;
}
inline WorldMigrationByteBindings DocumentBindings(unsigned seed, std::size_t width) {
    const auto document = Declaration(seed, width);
    const auto digest = worldloom::tests::IndependentSHA256(document);
    return {document.size(), document.size(), document.size(), digest, digest, digest};
}
inline WorldMigrationByteBindings ActiveBindings() {
    const auto first_document = Declaration(51, 96);
    const auto middle_document = Declaration(73, 48);
    const auto last_document = Declaration(91, 104);
    auto prefix = Frame(first_document, 2);
    const auto middle = Frame(middle_document, 5), last = Frame(last_document, 7);
    prefix.insert(prefix.end(), middle.begin(), middle.end());
    prefix.insert(prefix.end(), last.begin(), last.end());
    auto actual = prefix;
    constexpr std::array<u8, 13> tail{'W', 'L', 'J', '1', 3, 0, 0, 0, 't', 'a', 'i', 'l', '!'};
    actual.insert(actual.end(), tail.begin(), tail.end());
    return {last_document.size(), prefix.size(), actual.size(),
        worldloom::tests::IndependentSHA256(last_document), worldloom::tests::IndependentSHA256(prefix),
        worldloom::tests::IndependentSHA256(actual)};
}
inline WorldMigrationFrameBinding FrameBinding(unsigned seed, std::size_t width, Revision revision, u64 begin = 0) {
    const auto document = Declaration(seed, width);
    const auto frame = Frame(document, revision);
    return {{begin, begin + frame.size(), 3, revision}, frame.size(), worldloom::tests::IndependentSHA256(frame),
        document.size(), worldloom::tests::IndependentSHA256(document)};
}

inline WorldMigrationReference Reference(std::string_view name) {
    const std::string specification = "migration specification: " + std::string(name) + "@1";
    return {Key(name, "Method"), 1, worldloom::tests::IndependentSHA256(std::string_view(specification))};
}
inline WorldMigrationBoundaryContext Context(Revision revision = 7, bool target = false) {
    return {3, WorldRuntimeProfile::RELATIONS, {1201, 4}, 9,
            target ? DefinitionVersion{3} : DefinitionVersion{2},
            target ? TimeDomainVersion{4} : TimeDomainVersion{3}, revision, -17};
}
inline WorldMigrationFieldSelector Field(u32 id) { return {{WorldAddress{1201, 1}, 41}, id}; }
inline RuleImplementationSource RuleSource(u64 version = 2) {
    const char bytes[]{'o', 'l', 'd', '\0', static_cast<char>(0xff)};
    return {std::string(bytes, sizeof(bytes)), version, version == 2 ? u64{9001} : u64{9002}};
}
inline PropertyValue RawText() {
    const char bytes[]{'\0', static_cast<char>(0xff), static_cast<char>(0xc0),
                       static_cast<char>(0xaf), static_cast<char>(0x80), 'A'};
    return PropertyValue(std::string(bytes, sizeof(bytes)));
}
inline PropertyValue NewText() {
    const char bytes[]{'n', 'e', 'w', '\0', static_cast<char>(0x80)};
    return PropertyValue(std::string(bytes, sizeof(bytes)));
}
inline WorldMigrationQuery FieldQuery(std::string_view name, u32 id,
                                     const std::optional<PropertyValue>& expected,
                                     WorldMigrationQueryBoundary boundary = WorldMigrationQueryBoundary::TARGET_FIRST) {
    WorldMigrationQuery query;
    query.reference = Reference(name);
    query.subject = WorldMigrationFieldExpectation{boundary, Field(id), expected};
    return query;
}
inline WorldMigrationQuery PreservedQuery() {
    WorldMigrationQuery query;
    query.reference = Reference("q06-preserved"); query.subject = WorldMigrationPreservedState{};
    return query;
}
inline WorldMigrationPlanDocument ExpectedFieldConversionPlan() {
    WorldMigrationPlanDocument plan;
    plan.key = Key("plan-conversion"); plan.version = 7;
    plan.source_key = Key("segment-source"); plan.source_context = Context();
    plan.source_bytes = DocumentBindings(37, 72);
    plan.target_key = Key("segment-target"); plan.target_context = Context(7, true);
    plan.converter = Reference("count-to-real");
    plan.entities = {{IssuedEntityIdentity{WorldAddress{1201, 1}, 41}, IssuedEntityIdentity{WorldAddress{1201, 1}, 41}}};
    WorldMigrationFieldMapping convert;
    convert.operation = WorldMigrationFieldOperation::CONVERT;
    convert.source = Field(0); convert.target = Field(0);
    convert.source_value = PropertyValue(i64{17}); convert.target_value = PropertyValue(17.0);
    convert.meaning_before = "count"; convert.meaning_after = "count";
    convert.unit_before = "item"; convert.unit_after = "item";
    convert.conversion_policy = WorldMigrationConversionPolicy::REVERSIBLE;
    convert.inverse_converter = Reference("real-to-count");
    WorldMigrationFieldMapping archive;
    archive.operation = WorldMigrationFieldOperation::CONVERT;
    archive.source = Field(1); archive.target = Field(1);
    archive.source_value = PropertyValue(i64{-3}); archive.target_value = PropertyValue(u64{3});
    archive.meaning_before = "debt"; archive.meaning_after = "magnitude";
    archive.unit_before = "item"; archive.unit_after = "item";
    archive.converter = Reference("absolute-value");
    archive.conversion_policy = WorldMigrationConversionPolicy::SOURCE_ARCHIVE_ONLY;
    WorldMigrationFieldMapping text;
    text.source = Field(2); text.target = Field(2); text.source_value = RawText(); text.target_value = RawText();
    WorldMigrationFieldMapping negative_zero;
    negative_zero.source = Field(3); negative_zero.target = Field(3);
    negative_zero.source_value = PropertyValue(-0.0); negative_zero.target_value = PropertyValue(-0.0);
    WorldMigrationFieldMapping boolean;
    boolean.source = Field(4); boolean.target = Field(4);
    boolean.source_value = PropertyValue(true); boolean.target_value = PropertyValue(true);
    WorldMigrationFieldMapping remove;
    remove.operation = WorldMigrationFieldOperation::REMOVE; remove.source = Field(5);
    remove.source_value = PropertyValue(std::numeric_limits<u64>::max()); remove.meaning_before = "legacy marker";
    WorldMigrationFieldMapping add;
    add.operation = WorldMigrationFieldOperation::ADD; add.target = Field(6); add.target_value = NewText();
    add.meaning_after = "new marker";
    plan.fields = {convert, archive, text, negative_zero, boolean, remove, add};
    plan.losses = {
        {WorldMigrationLossKind::CURRENT_FIELD_MEANING_CHANGED, Field(1), PropertyValue(i64{-3}), "debt", "sign archived"},
        {WorldMigrationLossKind::CURRENT_FIELD_REMOVED, Field(5), PropertyValue(std::numeric_limits<u64>::max()),
            "legacy marker", "field retired"}
    };
    plan.old_rules = {{11, RuleSource(2)}, {11, RuleSource(3)}};
    plan.recovery = Reference("archive-read");
    plan.queries = {
        FieldQuery("q01-source", 0, PropertyValue(i64{17}), WorldMigrationQueryBoundary::SOURCE_CAPTURE),
        FieldQuery("q02-convert", 0, PropertyValue(17.0)), FieldQuery("q03-archive", 1, PropertyValue(u64{3})),
        FieldQuery("q04-removed", 5, std::nullopt), FieldQuery("q05-added", 6, NewText()), PreservedQuery()
    };
    return plan;
}
inline WorldMigrationPlanDocument ExpectedRevisionZeroNoopPlan() {
    WorldMigrationPlanDocument plan;
    plan.key = Key("plan-empty"); plan.version = 1;
    plan.source_key = Key("segment-empty-source"); plan.source_context = Context(0);
    plan.source_bytes = DocumentBindings(19, 64);
    plan.target_key = Key("segment-empty-target"); plan.target_context = Context(0);
    plan.converter = Reference("identity"); plan.recovery = Reference("archive-read");
    plan.queries = {PreservedQuery()};
    return plan;
}
inline WorldMigrationPlanDocument ExpectedActiveJournalPlan() {
    auto plan = ExpectedFieldConversionPlan();
    plan.key = Key("plan-active"); plan.source_key = Key("segment-active-source");
    plan.target_key = Key("segment-active-target"); plan.source_bytes = ActiveBindings();
    plan.pending = {{IssuedActionIdentity{WorldAddress{1201, 1}, 17}, ActionState::WAITING, 4, -21, RuleSource(2)}};
    WorldMigrationManualItem entity;
    entity.key = Key("item01-entity"); entity.subject = IssuedEntityIdentity{WorldAddress{1201, 1}, 41};
    entity.reason_kind = WorldMigrationManualReason::MEANING_UNRESOLVED; entity.reason = "entity decision";
    entity.responsible_role = Key("author", "Role");
    WorldMigrationManualItem field;
    field.key = Key("item02-field"); field.subject = Field(0);
    field.reason_kind = WorldMigrationManualReason::EXTERNAL_INPUT_MISSING; field.reason = "unit evidence";
    field.responsible_role = Key("author", "Role"); field.decision = Reference("field-decision");
    WorldMigrationManualItem action;
    action.key = Key("item03-action"); action.subject = IssuedActionIdentity{WorldAddress{1201, 1}, 17};
    action.reason_kind = WorldMigrationManualReason::ACTIVE_POLICY_UNRESOLVED; action.reason = "continuation decision";
    action.responsible_role = Key("operator", "Role");
    WorldMigrationManualItem rule;
    rule.key = Key("item04-rule"); rule.subject = WorldMigrationRuleSelector{11, RuleSource(2)};
    rule.reason_kind = WorldMigrationManualReason::RULE_SOURCE_UNAVAILABLE; rule.reason = "implementation lookup";
    rule.responsible_role = Key("operator", "Role"); rule.decision = Reference("source-decision");
    plan.manual_items = {entity, field, action, rule};
    return plan;
}
inline WorldMigrationPlanDocument ExpectedPlan(std::string_view name) {
    if (name == "field_conversion") return ExpectedFieldConversionPlan();
    if (name == "revision_zero_noop") return ExpectedRevisionZeroNoopPlan();
    if (name == "active_journal") return ExpectedActiveJournalPlan();
    throw std::logic_error("固定计划样本不存在");
}
inline WorldMigrationLinkDocument ExpectedLink(std::string_view name) {
    WorldMigrationLinkDocument link;
    link.plan = ExpectedPlan(name);
    link.source.key = link.plan.source_key;
    auto& descriptor = link.source.descriptor;
    const auto& context = link.plan.source_context; const auto& bytes = link.plan.source_bytes;
    descriptor.kind = name == "active_journal" ? WorldMigrationSourceKind::WLJ1_SEGMENT : WorldMigrationSourceKind::WLC1_DOCUMENT;
    descriptor.schema_version = context.schema_version; descriptor.profile = context.profile;
    descriptor.address = context.address; descriptor.time_domain = context.time_domain;
    descriptor.definition_version = context.definition_version; descriptor.time_domain_version = context.time_domain_version;
    descriptor.revision = context.revision; descriptor.time = context.time;
    descriptor.checkpoint_bytes = bytes.checkpoint_bytes; descriptor.complete_prefix_bytes = bytes.complete_prefix_bytes;
    descriptor.actual_bytes = bytes.actual_bytes; descriptor.checkpoint_sha256 = bytes.checkpoint_sha256;
    descriptor.complete_prefix_sha256 = bytes.complete_prefix_sha256; descriptor.actual_sha256 = bytes.actual_sha256;
    if (name == "active_journal") {
        const auto first = FrameBinding(51, 96, 2);
        const auto last = FrameBinding(91, 104, 7, 208);
        descriptor.journal = WorldCapturedJournalSegment{first.boundary, last.boundary, 3, 4, true};
        link.source.frames = WorldMigrationJournalBindings{first, last};
    }
    link.target.key = link.plan.target_key; link.target.context = link.plan.target_context;
    link.target.first = name == "revision_zero_noop" ? FrameBinding(19, 64, 0) : FrameBinding(113, 80, 7);
    for (const auto& sample : samples) {
        if (sample.name == name) {
            link.plan_bytes = sample.plan.size(); link.plan_sha256 = worldloom::tests::IndependentSHA256(sample.plan);
            return link;
        }
    }
    throw std::logic_error("固定关联样本不存在");
}
'''

def validate_header_arrays(header: Path, records: dict) -> None:
    raw_header = header.read_bytes()
    text = raw_header.decode('utf-8')
    for sample, record in records.items():
        for kind in ['plan', 'wlm1']:
            name = sample + '_' + kind
            pattern = r'inline constexpr std::array<u8, (\d+)> ' + re.escape(name) + r'\{(.*?)\n\};'
            matches = re.findall(pattern, text, re.S)
            require(len(matches) == 1, name)
            width, block = matches[0]
            actual = bytes(int(token, 16) for token in re.findall(r'0x([0-9a-f]{2})', block))
            require(len(actual) == int(width) == record[kind + '_bytes'], "迁移样本结构不匹配")
            require(actual == record[kind], "迁移样本结构不匹配")
            require(sha(actual) == record[kind + '_sha256'], "迁移样本结构不匹配")
    require(not raw_header.startswith(b'\xef\xbb\xbf') and b'\r' not in raw_header, "迁移样本结构不匹配")

def main():
    plans = {'field_conversion': conversion_plan(), 'revision_zero_noop': empty_plan(), 'active_journal': active_plan()}
    records = {}
    for name, plan in plans.items():
        encoded = write_plan(plan)
        raw = bytes(encoded.data)
        link = link_facts(name, plan, raw)
        link_writer = write_link(link, raw)
        wlm = bytes(link_writer.data)
        require(read_plan(raw) == plan, "迁移样本结构不匹配")
        require(read_link(wlm) == link, "迁移样本结构不匹配")
        records[name] = {'plan': raw, 'wlm1': wlm, 'offsets_plan': encoded.offsets, 'offsets_wlm1': link_writer.offsets,
                         'plan_bytes': len(raw), 'plan_sha256': sha(raw), 'wlm1_bytes': len(wlm), 'wlm1_sha256': sha(wlm),
                         'payload_fnv1a64': fnv(wlm[24:])}
        (OUT / (name + '.plan')).write_bytes(raw)
        (OUT / (name + '.wlm1')).write_bytes(wlm)
    prelude = '''#pragma once

#include <worldloom/kernel/world_migration.hpp>
#include "independent_sha256.hpp"
#include <array>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::tests::world_migration_schema1_golden {
using namespace worldloom::kernel;

// 固定小端协议载荷用于旧格式解码、规范重编码和字段兼容检查。
'''
    arrays = '\n'.join(array_cpp(name + '_' + kind, record[kind]) for name, record in records.items() for kind in ['plan', 'wlm1'])
    samples = '''
struct Sample {
    std::string_view name;
    std::span<const u8> plan, wlm1;
    u64 payload_fnv1a64;
};
inline constexpr std::array samples{
'''
    samples += ',\n'.join('    Sample{"' + name + '", ' + name + '_plan, ' + name + '_wlm1, ' + str(record['payload_fnv1a64']) + 'ull}' for name, record in records.items()) + '\n};\n'
    header = prelude + arrays + samples + '\n// 类型化期望直接构造，不读取固定字节或调用受测编解码器。\n' + EXPECTED_CPP + '\n} // namespace worldloom::tests::world_migration_schema1_golden\n'
    HEADER.write_text(header, encoding='utf-8', newline='\n')
    validate_header_arrays(HEADER, records)
    layout = {'schema': 1, 'records': {
        name: {key: value for key, value in record.items() if key not in ['plan', 'wlm1']}
        for name, record in records.items()}}
    (OUT / 'layout.json').write_text(json.dumps(layout, ensure_ascii=False, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(json.dumps({'samples': len(records), 'header': HEADER.name}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='重生成独立迁移计划与WLM1固定样本')
    parser.add_argument('--output-dir', required=True, help='项目外部尚不存在的临时输出目录')
    args = parser.parse_args()
    OUT = temporary_directory(args.output_dir)
    OUT.mkdir(parents=True, exist_ok=False)
    HEADER = OUT / 'world_migration_schema1_golden.hpp'
    main()
