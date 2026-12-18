from __future__ import annotations

import argparse
import copy
import importlib.util
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def load(path, name):
    specification = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(specification)
    specification.loader.exec_module(module)
    return module


def generate(overlay, base_fields, base, encoder, default_header):
    base.require(overlay['schema_version'] == 1 and overlay['source_dispatch'] == 2, 'unsupported EXACT policy')
    regenerated_header, default_raw = base.generate(base_fields, encoder)
    base.require(default_header == regenerated_header, 'shared DEFAULT header differs from independent fields')
    default_cases = {item['fields']['name']: item['fields'] for item in base_fields['cases']}
    base_paths = {row['relative']: index for index, row in enumerate(base_fields['artifacts'])}
    names = [item['name'] for item in overlay['cases']]
    base.require(len(names) == len(set(names)) and all(len(base.relative_name(name)) == 1 for name in names), 'duplicate or invalid EXACT case name')
    generated = {}
    shared_indices = {}
    for item in overlay['cases']:
        base_name = item['base_name']; name = item['name']
        base.require(len(base.relative_name(base_name)) == 1 and base_name in default_cases, 'invalid shared case name')
        case = copy.deepcopy(default_cases[base_name])
        case['name'] = name; case['source_dispatch']['action'] = overlay['source_dispatch']
        case['source_runtime_installation'] = copy.deepcopy(overlay['source_runtime_installation'])
        byte_rows = {}
        for path, raw in default_raw.items():
            if not path.startswith(base_name + '/') or path.endswith('.raw'):
                continue
            relative = name + path[len(base_name):]
            generated[relative] = raw
            shared_indices[relative] = base_paths[path]
            if path.endswith('.wlc'):
                byte_rows[Path(path).stem] = raw
        plan, unused_entries = base.independent_plan(encoder, case, byte_rows)
        generated[name + '/plan2.raw'] = bytes(plan.data)
    paths = [row['relative'] for row in overlay['artifacts']]
    base.require(len(paths) == len(set(paths)) and set(paths) == set(generated), 'EXACT artifact collection differs')
    header = ['#pragma once', '', '#include "world_migration_execution_schema2_strong_fixed_bytes.hpp"',
              '#include <span>', '#include <string_view>', '', 'namespace worldloom::tests::migration_execution_schema2_strong_exact {',
              'using namespace kernel;', '']
    plan_names = {}
    for row in overlay['artifacts']:
        relative = row['relative']; base.relative_name(relative)
        raw = generated[relative]
        base.require(len(raw) == row['bytes'], 'independent EXACT byte length differs: ' + relative)
        if relative.endswith('.raw'):
            array = 'kExactPlan' + str(len(plan_names)); plan_names[relative] = array
            header += encoder.array_lines(array, raw)
    header += ['struct FixedArtifact {std::string_view relative; std::span<const u8> bytes;};',
               'inline constexpr FixedArtifact fixed_artifacts[] = {']
    for row in overlay['artifacts']:
        relative = row['relative']
        value = plan_names[relative] if relative in plan_names else 'worldloom::tests::migration_execution_schema2_strong::fixed_artifacts[' + str(shared_indices[relative]) + '].bytes'
        header.append('    {"' + relative + '", ' + value + '},')
    header += ['};', '}', '']
    return ('\n'.join(header)).encode('utf-8'), generated


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--fields', type=Path, default=Path(__file__).with_name('migration_execution_strong_exact_fields.json'))
    parser.add_argument('--base-fields', type=Path, default=Path(__file__).with_name('migration_execution_strong_fields.json'))
    parser.add_argument('--base-generator', type=Path, default=Path(__file__).with_name('generate_migration_execution_strong_samples.py'))
    parser.add_argument('--encoder', type=Path, default=Path(__file__).with_name('generate_migration_schema2_samples.py'))
    parser.add_argument('--shared-header', type=Path, default=Path(__file__).resolve().parents[1] / 'tests/support/world_migration_execution_schema2_strong_fixed_bytes.hpp')
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()
    base = load(args.base_generator, 'strong_shared_independent_writer')
    encoder = load(args.encoder, 'migration_independent_encoder')
    output_dir = encoder.output_directory(args.output_dir)
    current = args.output_dir.expanduser().absolute()
    while current != current.parent:
        base.require(not current.is_symlink(), 'output path contains symbolic link')
        current = current.parent
    header, raw = generate(encoder.strict(args.fields), encoder.strict(args.base_fields), base, encoder, args.shared_header.read_bytes())
    output_dir.mkdir(parents=True)
    name = 'world_migration_execution_schema2_strong_exact_fixed_bytes.hpp'
    base.exclusive_bytes(output_dir, name, header)
    for relative, value in raw.items():
        base.exclusive_bytes(output_dir, relative, value)


if __name__ == '__main__':
    main()
