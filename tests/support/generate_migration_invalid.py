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
BASE_DIR: Path
BASE: bytes
GOLDEN: dict
SOURCE: dict
OFFSET_LINK: dict
OFFSET_PLAN: dict
PLAN_START: int
HEADER: Path
MAXIMUM_FRAME_BYTES = (256 << 20) + 24 + 32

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



def sha(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def fnv(raw: bytes) -> int:
    result = 14695981039346656037
    for byte in raw:
        result ^= byte
        result = (result * 1099511628211) % (1 << 64)
    return result


def document(seed: int, width: int) -> bytes:
    payload = bytes((seed + 29 * index) & 255 for index in range(width - 24))
    return struct.pack('<IIQQ', 0x31434C57, 3, len(payload), fnv(payload)) + payload


def frame(raw: bytes, revision: int) -> bytes:
    return struct.pack('<IIQQQ', 0x314A4C57, 3, revision, len(raw), fnv(raw)) + raw


class Fixture:
    def __init__(self, name: str, error: str, stage: str, reason: str):
        self.name, self.error, self.stage, self.reason = name, error, stage, reason
        self.raw = bytearray(BASE)
        self.changes = []

    def patch(self, path: str, encoded: bytes, inner: bool = False):
        row = (OFFSET_PLAN if inner else OFFSET_LINK)[path]
        begin = row['begin'] + (PLAN_START if inner else 0)
        require(row['bytes'] == len(encoded), (path, row['bytes'], len(encoded)))
        old = bytes(self.raw[begin:begin+len(encoded)])
        self.raw[begin:begin+len(encoded)] = encoded
        self.changes.append({'path': ('plan.' if inner else '') + path,
                             'begin': begin, 'end': begin + len(encoded),
                             'before_hex': old.hex(), 'after_hex': encoded.hex()})

    def number(self, path: str, value: int, inner: bool = False):
        row = (OFFSET_PLAN if inner else OFFSET_LINK)[path]
        self.patch(path, struct.pack({1: '<B', 4: '<I', 8: '<Q'}[row['bytes']], value), inner)

    def bind_number(self, suffix: str, value: int):
        self.number('source.bytes.' + suffix, value)
        self.number('source_bytes.' + suffix, value, True)

    def bind_digest(self, suffix: str, digest: str):
        self.patch('source.bytes.' + suffix, bytes.fromhex(digest))
        self.patch('source_bytes.' + suffix, bytes.fromhex(digest), True)

    def frame_fields(self, prefix: str, raw: bytes, revision: int, begin: int):
        encoded = frame(raw, revision)
        for field, value in [('begin', begin), ('end', begin+len(encoded)), ('schema_version', 3),
                             ('revision', revision), ('frame_bytes', len(encoded)), ('checkpoint_bytes', len(raw))]:
            self.number(prefix + '.' + field, value)
        self.patch(prefix + '.frame_sha256', bytes.fromhex(sha(encoded)))
        self.patch(prefix + '.checkpoint_sha256', bytes.fromhex(sha(raw)))

    def prefix(self, prefix: bytes, tail: bytes = b'WLJ1\x03\x00\x00\x00tail!'):
        self.bind_number('complete_prefix_bytes', len(prefix))
        self.bind_number('actual_bytes', len(prefix) + len(tail))
        self.bind_digest('complete_prefix_sha256', sha(prefix))
        self.bind_digest('actual_sha256', sha(prefix + tail))

    def finish(self) -> dict:
        plan_width = int.from_bytes(self.raw[OFFSET_LINK['plan.bytes']['begin']:OFFSET_LINK['plan.bytes']['end']], 'little')
        require(plan_width == len(self.raw) - PLAN_START, "迁移样本结构不匹配")
        self.patch('plan.sha256', hashlib.sha256(self.raw[PLAN_START:]).digest())
        checksum = fnv(bytes(self.raw[24:]))
        self.patch('header.fnv1a64', struct.pack('<Q', checksum))
        raw = bytes(self.raw)
        require(len(raw) == len(BASE), "迁移样本结构不匹配")
        require(int.from_bytes(raw[0:4], 'little') == 0x314D4C57, "迁移样本结构不匹配")
        require(int.from_bytes(raw[4:8], 'little') == 1, "迁移样本结构不匹配")
        require(int.from_bytes(raw[8:16], 'little') == len(raw) - 24, "迁移样本结构不匹配")
        require(int.from_bytes(raw[16:24], 'little') == fnv(raw[24:]), "迁移样本结构不匹配")
        stored_plan_sha = raw[OFFSET_LINK['plan.sha256']['begin']:OFFSET_LINK['plan.sha256']['end']]
        require(stored_plan_sha == hashlib.sha256(raw[PLAN_START:]).digest(), "迁移样本结构不匹配")
        patches = [{'offset': i, 'value': new} for i, (old, new) in enumerate(zip(BASE, raw)) if old != new]
        rebuilt = bytearray(BASE)
        for patch in patches:
            rebuilt[patch['offset']] = patch['value']
        require(bytes(rebuilt) == raw, "迁移样本结构不匹配")
        (OUT / (self.name + '.wlm1')).write_bytes(raw)
        return {'name': self.name, 'expected_error': self.error, 'rejection_stage': self.stage,
                'reason': self.reason, 'bytes': len(raw), 'sha256': sha(raw),
                'plan_bytes': plan_width, 'plan_sha256': sha(raw[PLAN_START:]), 'payload_fnv1a64': checksum,
                'changes': self.changes, 'literal_patches': patches}


def link_value(fixture: Fixture, path: str) -> int:
    row = OFFSET_LINK[path]
    return int.from_bytes(fixture.raw[row['begin']:row['end']], 'little')


def main():
    require(sha(BASE) == SOURCE['wlm1_sha256'], "迁移样本结构不匹配")
    controls = []

    gap = Fixture('two_frames_with_gap', 'INVALID', 'source_frame_cardinality',
                  'Two complete frames retain an 80-byte gap; zero middle frames require exact adjacency.')
    gap.number('source.complete_frames', 2)
    gap.number('source.frame_attempts', 3)
    require(link_value(gap, 'source.last.begin') - link_value(gap, 'source.first.end') == 80, "迁移样本结构不匹配")
    controls.append(gap)

    conflict = Fixture('same_revision_conflicting_checkpoint', 'INVALID', 'same_revision_original_bytes',
                       'First and last revisions are both 7 with equal 104-byte checkpoints and 136-byte frames, '
                       'but different original checkpoint and frame digests; total prefix width is otherwise exact.')
    first, last = document(101, 104), document(91, 104)
    first_frame, last_frame = frame(first, 7), frame(last, 7)
    conflict.frame_fields('source.first', first, 7, 0)
    conflict.frame_fields('source.last', last, 7, 2*len(last_frame))
    conflict.prefix(first_frame + last_frame + last_frame)
    require(sha(first) != sha(last), "迁移样本结构不匹配")
    require(link_value(conflict, 'source.bytes.complete_prefix_bytes') == 3*len(last_frame), "迁移样本结构不匹配")
    controls.append(conflict)

    maximum = Fixture('middle_frame_maximum_plus_one', 'INVALID', 'middle_frame_maximum_width',
                      'Three complete frames imply exactly one middle frame. The 268435513-byte gap is '
                      'one byte above the maximum 268435512-byte complete frame. No giant original input is generated or hashed.')
    between = MAXIMUM_FRAME_BYTES + 1
    prefix_width = 128 + between + 136
    maximum.number('source.last.begin', 128 + between)
    maximum.number('source.last.end', prefix_width)
    maximum.bind_number('complete_prefix_bytes', prefix_width)
    maximum.bind_number('actual_bytes', prefix_width+13)
    require(link_value(maximum, 'source.last.begin') - link_value(maximum, 'source.first.end') == between, "迁移样本结构不匹配")
    controls.append(maximum)

    repeat = Fixture('same_revision_middle_different_width', 'INVALID', 'same_revision_entire_prefix_width',
                     'First and last are byte-identical 136-byte frame declarations at revision 7. '
                     'One 56-byte middle frame leaves a 328-byte prefix instead of three repeated frames totaling 408 bytes.')
    last = document(91, 104)
    minimum = document(0, 24)
    repeated = frame(last, 7)
    middle = frame(minimum, 7)
    repeat.frame_fields('source.first', last, 7, 0)
    repeat.frame_fields('source.last', last, 7, len(repeated)+len(middle))
    repeat.prefix(repeated + middle + repeated)
    require(len(middle) == 56, "迁移样本结构不匹配")
    require(link_value(repeat, 'source.bytes.complete_prefix_bytes') == 328 != 3*136, "迁移样本结构不匹配")
    controls.append(repeat)

    tail = Fixture('tail_equal_max_frame', 'INVALID', 'truncated_tail_maximum_width',
                   'The declared truncated tail is exactly 268435512 bytes, equal to the maximum complete frame; '
                   'an incomplete tail must be strictly shorter. Outer and embedded plan actual lengths agree. '
                   'No giant original tail is generated or hashed.')
    tail.bind_number('actual_bytes', link_value(tail, 'source.bytes.complete_prefix_bytes') + MAXIMUM_FRAME_BYTES)
    require(link_value(tail, 'source.bytes.actual_bytes') - link_value(tail, 'source.bytes.complete_prefix_bytes') == MAXIMUM_FRAME_BYTES, "迁移样本结构不匹配")
    controls.append(tail)

    roles = Fixture('outer_source_target_contexts_swapped', 'INVALID', 'outer_inner_context_redundancy',
                    'Both outer contexts remain individually well-formed, but source and target versions are '
                    'reversed relative to the unchanged valid embedded plan.')
    for field in ['definition_version', 'time_domain_version']:
        source_row, target_row = OFFSET_LINK['source.context.'+field], OFFSET_LINK['target.context.'+field]
        source_raw, target_raw = BASE[source_row['begin']:source_row['end']], BASE[target_row['begin']:target_row['end']]
        roles.patch('source.context.'+field, target_raw)
        roles.patch('target.context.'+field, source_raw)
    controls.append(roles)

    keys = Fixture('plan_source_target_keys_swapped', 'INVALID', 'outer_inner_key_redundancy',
                   'Embedded source and target segment names are swapped; names are valid and distinct, '
                   'and the embedded plan byte digest is independently recomputed, but outer keys are unchanged.')
    source_name, target_name = OFFSET_PLAN['source_key.name.data'], OFFSET_PLAN['target_key.name.data']
    require(source_name['bytes'] == target_name['bytes'] == 21, "迁移样本结构不匹配")
    keys.patch('source_key.name.data', BASE[PLAN_START+target_name['begin']:PLAN_START+target_name['end']], True)
    keys.patch('target_key.name.data', BASE[PLAN_START+source_name['begin']:PLAN_START+source_name['end']], True)
    controls.append(keys)

    bytes_case = Fixture('plan_source_checkpoint_bound_to_target', 'INVALID', 'outer_inner_source_byte_redundancy',
                         'Only the embedded source checkpoint length and digest are copied from target first; '
                         'both source total lengths remain valid, but they do not match the outer actual source binding.')
    for suffix in ['checkpoint_bytes', 'checkpoint_sha256']:
        target_row = OFFSET_LINK['target.first.'+suffix]
        bytes_case.patch('source_bytes.'+suffix, BASE[target_row['begin']:target_row['end']], True)
    controls.append(bytes_case)

    remaining = Fixture('plan_field_count_exceeds_remaining', 'INVALID', 'plan_collection_minimum_width',
                        'The field count is 1000 with only 2702 remaining bytes after the count; '
                        'the 70-byte minimum allows at most 38 entries. Aggregate default capacity has not been exceeded.')
    remaining.number('fields.count', 1000, True)
    require(SOURCE['plan_bytes'] - OFFSET_PLAN['fields.count']['end'] == 2702, "迁移样本结构不匹配")
    require(1000 <= 100000-1 and 1000 > 2702//70, "迁移样本结构不匹配")
    controls.append(remaining)

    capacity = Fixture('plan_field_count_exceeds_capacity', 'CAPACITY_EXCEEDED', 'plan_aggregate_entry_budget',
                       'The field count is 100001 after one entity mapping, exceeding the default '
                       '100000 aggregate entries; rejection must precede reserve or variant parsing.')
    capacity.number('fields.count', 100001, True)
    require(100001 > 100000-1, "迁移样本结构不匹配")
    controls.append(capacity)

    presence = Fixture('plan_field_source_presence_two', 'INVALID', 'plan_field_optional_presence',
                       'The first field source-selector presence is 2 while the complete original selector payload remains; '
                       'the encoded plan SHA and outer FNV both match the actual changed bytes.')
    presence.number('fields[0].source.presence', 2, True)
    controls.append(presence)

    version = Fixture('embedded_plan_schema_two', 'VERSION', 'embedded_plan_version_dispatch',
                      'The outer WLM1 schema remains 1 with matching payload FNV and embedded byte SHA; '
                      'only the embedded plan schema is unsupported version 2.')
    version.number('schema_version', 2, True)
    controls.append(version)

    facts = [control.finish() for control in controls]
    prelude = '''#pragma once

#include "world_migration_schema1_golden.hpp"
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

namespace worldloom::tests::world_migration_schema1_invalid {
using worldloom::core::ErrorCode;
using worldloom::core::u8;
namespace golden = worldloom::tests::world_migration_schema1_golden;

struct BytePatch { std::size_t offset; u8 value; };

// 差异字节、原计划SHA与外层FNV已独立固化；这里只应用固定补丁。
template<std::size_t N, std::size_t Count>
constexpr std::array<u8, N> WithLiteralPatches(const std::array<u8, N>& source,
                                             const std::array<BytePatch, Count>& patches) {
    auto result = source;
    for (const auto& patch : patches) result.at(patch.offset) = patch.value;
    return result;
}

'''
    arrays = []
    for fact in facts:
        rows = [f"    BytePatch{{{row['offset']}, 0x{row['value']:02x}}}" for row in fact['literal_patches']]
        arrays.append(f"inline constexpr auto {fact['name']} = WithLiteralPatches(golden::active_journal_wlm1,\n"
                      + '    std::array{\n' + ',\n'.join(rows) + '\n});\n')
    metadata = '''
struct Sample {
    std::string_view name;
    std::span<const u8> bytes;
    ErrorCode expected_error;
    std::string_view rejection_stage;
};
inline constexpr std::array samples{
'''
    metadata += ',\n'.join('    Sample{"' + fact['name'] + '", ' + fact['name']
                            + ', ErrorCode::ERR_WORLD_MIGRATION_' + fact['expected_error']
                            + ', "' + fact['rejection_stage'] + '"}' for fact in facts) + '\n};\n'
    text = prelude + '\n'.join(arrays) + metadata + '\n} // namespace worldloom::tests::world_migration_schema1_invalid\n'
    HEADER.write_text(text, encoding='utf-8', newline='\n')

    emitted = HEADER.read_text(encoding='utf-8')
    for fact in facts:
        match = re.search(r'inline constexpr auto ' + re.escape(fact['name'])
                          + r' = WithLiteralPatches\(golden::active_journal_wlm1,\s*std::array\{(.*?)\n\}\);', emitted, re.S)
        require(match, "迁移样本结构不匹配")
        reconstructed = bytearray(BASE)
        for offset, byte in re.findall(r'BytePatch\{(\d+), 0x([0-9a-f]{2})\}', match.group(1)):
            reconstructed[int(offset)] = int(byte, 16)
        require(bytes(reconstructed) == (OUT / (fact['name']+'.wlm1')).read_bytes(), "迁移样本结构不匹配")
        require(sha(bytes(reconstructed)) == fact['sha256'], "迁移样本结构不匹配")
    print(json.dumps({'samples': len(facts), 'header': HEADER.name,
                      'errors': {error: sum(fact['expected_error'] == error for fact in facts)
                                 for error in ['INVALID', 'VERSION', 'CAPACITY_EXCEEDED']}}, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='重生成独立WLM1负样本')
    parser.add_argument('--base-dir', required=True, help='项目外部的正样本临时目录')
    parser.add_argument('--output-dir', required=True, help='项目外部尚不存在的临时输出目录')
    args = parser.parse_args()
    BASE_DIR = temporary_directory(args.base_dir, must_exist=True)
    base_file = (BASE_DIR / 'active_journal.wlm1').resolve(strict=True)
    offset_file = (BASE_DIR / 'layout.json').resolve(strict=True)
    if not base_file.is_relative_to(BASE_DIR) or not offset_file.is_relative_to(BASE_DIR):
        raise ValueError('正样本原档和偏移必须位于来源目录内')
    OUT = temporary_directory(args.output_dir)
    BASE = base_file.read_bytes()
    GOLDEN = json.loads(offset_file.read_text(encoding='utf-8'))
    SOURCE = GOLDEN['records']['active_journal']
    OFFSET_LINK = {row['path']: row for row in SOURCE['offsets_wlm1']}
    OFFSET_PLAN = {row['path']: row for row in SOURCE['offsets_plan']}
    PLAN_START = OFFSET_LINK['plan.raw']['begin']
    OUT.mkdir(parents=True, exist_ok=False)
    HEADER = OUT / 'world_migration_schema1_invalid.hpp'
    main()
