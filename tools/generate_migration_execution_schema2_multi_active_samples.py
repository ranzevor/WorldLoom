from pathlib import Path
import ast
import argparse
import re
import copy
import importlib.util
import inspect
import json
import sys
ROOT = Path(__file__).absolute().parents[1]
parser = argparse.ArgumentParser(description='从独立字段与线性布局重建两个真实活动的迁移额度样本')
parser.add_argument('--output', required=True, help='项目外部尚不存在的临时输出目录')
argument = parser.parse_args().output

def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(result)
    return result
g = load(ROOT / 'tools/generate_migration_schema2_samples.py', 'multi_active_linear_writer')
official = load(ROOT / 'tools/generate_migration_execution_schema2_samples.py', 'multi_active_plan_writer')

def require(ok, reason):
    if not ok:
        raise ValueError(reason)

def reject_links(path):
    current = Path(path.anchor)
    for part in path.parts[1:]:
        current /= part
        junction = getattr(current, 'is_junction', lambda: False)
        require(not current.is_symlink() and (not junction()), '输出路径含符号链接或目录联接: ' + str(current))

def checked_output(argument):
    repository = ROOT.absolute()
    requested = Path(argument).expanduser()
    if not requested.is_absolute():
        requested = Path.cwd() / requested
    reject_links(repository)
    reject_links(requested)
    output = g.output_directory(argument)
    reject_links(output)
    return output
OUT = checked_output(argument)
fields_path = ROOT / 'tools/migration_execution_schema2_multi_active_fields.json'
base_fields_path = ROOT / 'tools/migration_schema2_fields.json'
original_header_path = ROOT / 'tests/support/world_migration_execution_schema2_nonempty_fixed.hpp'
settings = g.strict(fields_path)
def fixed_field_types(value):
    require(type(value) in (dict, list, int, str), '独立字段包含错误类型')
    if type(value) is dict:
        for key, item in value.items():
            require(type(key) is str, '独立字段键类型错误')
            fixed_field_types(item)
    if type(value) is list:
        for item in value:
            fixed_field_types(item)
fixed_field_types(settings)

require(settings['schema_version'] == 1, '独立字段或布局不满足固定契约')
require(settings['source_rule'] == {'id_hex': '72', 'version': 1, 'content_fingerprint': 201}, '独立字段或布局不满足固定契约')
require(settings['source_actor'] == 41 and settings['source_rule_id'] == 11, '独立字段或布局不满足固定契约')
require(settings['second_start_action_id'] == 3 and settings['source_active_ids'] == [1, 3], '独立字段或布局不满足固定契约')
require(settings['source_default_rule_version'] == 1 and settings['exact_source_historical_rule_version'] == 2, '独立字段或布局不满足固定契约')
require(settings['scenes'] == [{'scenario': 1, 'states': [3]}, {'scenario': 2, 'states': [3, 5]}, {'scenario': 3, 'states': [7], 'requested_time': -16}], '独立字段或布局不满足固定契约')
require(set(settings) == {'schema_version', 'source_rule', 'source_actor', 'source_rule_id', 'second_start_request_id', 'second_start_parameters_hex', 'second_start_action_id', 'source_active_ids', 'source_default_rule_version', 'exact_source_historical_rule_version', 'scenes', 'expected_budgets'}, '独立字段集合不符')
require(settings['second_start_request_id'] == 103 and settings['second_start_parameters_hex'] == '7300ff', '第二活动请求与固定来源事实不符')
require(settings['expected_budgets'] == [{'name': 'options-evolution', 'base_entries_with_manual': 65, 'dynamic_typed_entries': 42, 'total_result_entries_with_manual': 107, 'total_typed_bytes': 3610}, {'name': 'options-equal', 'base_entries_with_manual': 73, 'dynamic_typed_entries': 32, 'total_result_entries_with_manual': 105, 'total_typed_bytes': 3276}], '独立预算字段不符')
old_arrays = {name: bytes((int(value, 16) for value in re.findall('0x([0-9a-fA-F]{2})', body))) for name, body in re.findall('inline constexpr u8 (\\w+)\\[\\] = \\{(.*?)\\};', original_header_path.read_text(encoding='utf-8'), re.S)}

def numeric(cp):
    return {row['field_id']: row['value']['value'] for row in cp['entities'][0]['fields']}

def set_numeric(cp, values):
    cp['entities'][0]['fields'] = [{'field_id': key, 'value': {'kind': 2, 'value': value}} for key, value in sorted(values.items())]

def phase(cp, action_id, state, time):
    revision = cp['revision'] + 1
    origin = {'address': copy.deepcopy(cp['address']), 'event_id': cp['next_event_id'], 'revision': revision, 'time': time, 'kind': 2, 'entity': 0, 'action_id': action_id, 'rule_id': 11, 'time_domain': cp['time_domain'], 'definition_version': cp['definition_version'], 'time_domain_version': cp['time_domain_version']}
    return {'state': state, 'revision': revision, 'time': time, 'effects_applied': True, 'reason_hex': '7200ff', 'reaction_rounds': 0, 'derived_event_count': 0, 'rule_source': {'id_hex': '72', 'version': 1, 'content_fingerprint': 201}, 'relation_effect_count': 1, 'relation_changes': [{'kind': 1, 'identity': cp['relations']['next_relation_id']}], 'relation_contributions': [{'role': 1, 'evaluator_index': 0, 'round': 0, 'effect_begin': 0, 'effect_count': 1}], 'origin': origin}

def fact_and_event(after, cp, action_id, result, mutations):
    after['relations']['facts'].append({'identity': cp['relations']['next_relation_id'], 'spec': {'type': {'type_id': 100, 'version': 1}, 'endpoints': [{'role_id': 2, 'entity': 41}], 'attributes': [{'attribute_id': 8, 'value': {'kind': 2, 'value': 1}}], 'begin': result['time'], 'planned_end': None}, 'created': {'address': copy.deepcopy(cp['address']), 'revision': result['revision'], 'time': result['time'], 'action_id': action_id, 'rule_id': 11}, 'closed': None})
    after['relations']['next_relation_id'] += 1
    after['events'].append({'event_id': cp['next_event_id'], 'kind': 2, 'address': copy.deepcopy(cp['address']), 'revision': result['revision'], 'time': result['time'], 'action_id': action_id, 'rule_id': 11, 'mutation_count': mutations, 'reaction_rounds': 0, 'derived_event_count': 0, 'entity_identity': 0, 'relation_effect_count': 1, 'origin': copy.deepcopy(result['origin'])})
    after['revision'] = result['revision']
    after['time'] = result['time']
    after['next_event_id'] += 1

def start_second(cp):
    require(cp['next_action_id'] == 3 and cp['next_event_id'] == 4 and (cp['revision'] == 3), '独立字段或布局不满足固定契约')
    after = copy.deepcopy(cp)
    values = numeric(cp)
    require(values[1] >= 5, '独立字段或布局不满足固定契约')
    values[1] += 1
    set_numeric(after, values)
    key = {'address': copy.deepcopy(cp['address']), 'actor': 41, 'target': 41, 'rule_id': 11, 'request_id': settings['second_start_request_id'], 'expected_revision': 0, 'at_time': None, 'parameters_hex': settings['second_start_parameters_hex'], 'action_id': 0, 'requested_state': 2}
    request = {**copy.deepcopy(key), 'action_id': 3}
    result = phase(cp, 3, 2, cp['time'])
    after['actions'].append({'action_id': 3, 'request': request, **copy.deepcopy(result), 'phases': [copy.deepcopy(result)]})
    after['active_actions'].append({'action_id': 3, 'request': copy.deepcopy(request), 'state': 2, 'started_revision': result['revision'], 'started_time': result['time'], 'reservations': [], 'rule_source': copy.deepcopy(result['rule_source']), 'start_origin': copy.deepcopy(result['origin'])})
    receipt = {'error_code': 0, 'action_id': 3, **copy.deepcopy(result)}
    after['receipts'].append({'request_id': settings['second_start_request_id'], 'kind': 2, 'request': key, 'receipt': receipt})
    after['next_action_id'] += 1
    fact_and_event(after, cp, 3, result, 1)
    return after

def advance(cp, action_id, state, requested_time):
    after = copy.deepcopy(cp)
    active = next((row for row in cp['active_actions'] if row['action_id'] == action_id))
    values = numeric(cp)
    require(values[1] >= 5, '独立字段或布局不满足固定契约')
    values[1] += 1
    if state == 7:
        for reservation in active['reservations']:
            require(reservation['operation'] == 2, '独立字段或布局不满足固定契约')
            values[reservation['field_id']] -= reservation['value']['value']
    set_numeric(after, values)
    time = cp['time'] if requested_time is None else requested_time
    result = phase(cp, action_id, state, time)
    request = copy.deepcopy(active['request'])
    request.update(request_id=0, at_time=requested_time, requested_state=state)
    action = next((row for row in after['actions'] if row['action_id'] == action_id))
    action.update(copy.deepcopy(result))
    action['request'] = copy.deepcopy(request)
    action['phases'].append(copy.deepcopy(result))
    if state in (5, 7):
        after['active_actions'] = [row for row in after['active_actions'] if row['action_id'] != action_id]
    else:
        destination = next((row for row in after['active_actions'] if row['action_id'] == action_id))
        destination['state'] = state
        destination['request'] = copy.deepcopy(request)
    fact_and_event(after, cp, action_id, result, 1 + (len(active['reservations']) if state == 7 else 0))
    return (after, {'error_code': 0, 'action_id': action_id, **copy.deepcopy(result)})
OriginalWriter = g.PlanWriter

class MultiWriter(OriginalWriter):

    def probe(self, path, scenario, target, blobs):
        selected = {'target-first': blobs['target-first']}
        for index in range(1, len(scenario['steps']) + 1):
            key = f'scenario-{scenario['scenario']}-step-{index}'
            selected[key] = blobs[f'action-{scenario['action']['value']}-' + key]
        return super().probe(path, scenario, target, selected)
g.PlanWriter = MultiWriter

def old_bindings(case):
    rows = {}
    for action in case['source_checkpoint']['actions']:
        key = (action['request']['rule_id'], action['rule_source']['id_hex'], action['rule_source']['version'], action['rule_source']['content_fingerprint'])
        rows[key] = action
    return [rows[key] for key in sorted(rows)]
plan_code = inspect.getsource(official.independent_plan)
old = 'w.array("old_rules", case["source_checkpoint"]["actions"], old_rule)'
require(plan_code.count(old) == 1, '独立字段或布局不满足固定契约')
plan_code = plan_code.replace(old, 'w.array("old_rules", old_bindings(case), old_rule)')
old = 'w.array("pending", [active], pending)'
require(plan_code.count(old) == 1, '独立字段或布局不满足固定契约')
plan_code = plan_code.replace(old, 'w.array("pending", case["source_checkpoint"]["active_actions"], pending)')
ast.parse(plan_code)
namespace = {'old_bindings': old_bindings}
exec(compile(plan_code, 'independent_multi_active_plan_writer', 'exec'), namespace)
write_plan = namespace['independent_plan']

def save(name, raw):
    relative = Path(name)
    require(not relative.is_absolute() and relative.parts and all((part not in ('.', '..') for part in relative.parts)), '产物路径必须为输出目录内的相对路径')
    path = OUT / relative
    reject_links(ROOT.absolute())
    reject_links(OUT)
    reject_links(path)
    require(path.resolve().is_relative_to(OUT), '产物路径超出输出目录')
    path.parent.mkdir(parents=True, exist_ok=True)
    reject_links(path)
    require(not path.exists(), '产物路径已存在')
    with path.open('xb') as stream:
        stream.write(raw)
header = ['#pragma once', '#include <worldloom/kernel/world_migration.hpp>', '#include <array>', '#include <span>', '#include <string_view>', 'namespace worldloom::tests::world_migration_execution_schema2_multi_active_fixed {', 'using namespace kernel;']
budget_cases = []
static_cases = g.full_cases(g.strict(base_fields_path))
for item in static_cases:
    pieces = official.prefix(item['source_checkpoint'])
    item['source_checkpoint'] = official.attach_prefix(item['source_checkpoint'], pieces)
    item['target_checkpoint'] = official.attach_prefix(item['target_checkpoint'], pieces)
    item['target_defaults'].append({'rule_id': 12, 'source': pieces[-1]})
require(checked_output(argument) == OUT, '输出目录边界改变')
OUT.mkdir(parents=True, exist_ok=False)
for index, name in enumerate(('options-evolution', 'options-equal')):
    case = copy.deepcopy(static_cases[index])
    require(case['name'] == name, '独立字段或布局不满足固定契约')
    require(bytes(g.checkpoint(case['source_checkpoint']).data) == old_arrays[f'kSample{index}_source'], '独立字段或布局不满足固定契约')
    source = start_second(case['source_checkpoint'])
    encoded = bytes(g.checkpoint(source).data)
    save(name + '/source.wlc', encoded)
    target = copy.deepcopy(source)
    target['definition_version'] = case['target_checkpoint']['definition_version']
    target['time_domain_version'] = case['target_checkpoint']['time_domain_version']
    target['relations']['options'] = copy.deepcopy(case['target_checkpoint']['relations']['options'])
    prototypes = copy.deepcopy(case['scenarios'])
    case['source_checkpoint'] = source
    case['target_checkpoint'] = target
    case['scenarios'] = []
    case['exact_active_policies'].append({**copy.deepcopy(case['exact_active_policies'][0]), 'action': {**copy.deepcopy(case['exact_active_policies'][0]['action']), 'value': 3}})
    blobs = {'source': encoded, 'target-first': bytes(g.checkpoint(target).data)}
    for action_id in (1, 3):
        for prototype in prototypes:
            scenario = copy.deepcopy(prototype)
            scenario['action']['value'] = action_id
            scenario['steps'] = []
            after = target
            for step_index, old_step in enumerate(prototype['steps'], 1):
                after, receipt = advance(after, action_id, old_step['requested_state'], old_step['requested_time'])
                scenario['steps'].append({'requested_state': old_step['requested_state'], 'requested_time': old_step['requested_time'], 'receipt': receipt, 'after_checkpoint': after})
                require(len(after['relations']['facts']) <= after['relations']['options']['limits']['max_facts'], '独立字段或布局不满足固定契约')
                key = f'action-{action_id}-scenario-{scenario['scenario']}-step-{step_index}'
                blobs[key] = bytes(g.checkpoint(after).data)
            case['scenarios'].append(scenario)
    for key, raw in blobs.items():
        if key != 'source':
            save(name + '/' + key + '.wlc', raw)
        header += g.array_lines(f'kSample{index}_' + key.replace('-', '_'), raw)
    plan, _ = write_plan(g, case, blobs)
    save(name + '/plan2.raw', bytes(plan.data))
    header += g.array_lines(f'kSample{index}_plan', bytes(plan.data))
    journal = g.journal(target, blobs['target-first'])
    save(name + '/target-first.wlj', journal)
    header += g.array_lines(f'kSample{index}_journal', journal)
    save(name + '/fields.json', (json.dumps(case, ensure_ascii=False, indent=2) + '\n').encode())
    typed = []
    qtypes = [3, 3, 4, 5] + [6] * 6
    for run in (1, 2, 3):
        for query_index, kind in enumerate(qtypes):
            if kind == 6 and run != 3:
                continue
            if run == 2 and query_index not in (0, 3):
                continue
            if run == 3 and query_index == 0:
                continue
            writer = g.PlanWriter()
            dynamic = 0
            if kind == 3:
                present = query_index == 1 and (not case['include_query2'])
                if present:
                    writer.definition('value', target['relations']['options']['types'][1])
                    dynamic = 1 + writer.entries
                tag = 1 if present else 0
            elif kind == 4:
                writer.limits('value', target['relations']['options']['limits'])
                tag = 2
            elif kind == 5:
                tag = 3
            else:
                writer.probe('value', case['scenarios'][query_index - 4], target, blobs)
                dynamic = writer.entries
                tag = 4
            typed.append({'tag': tag, 'bytes': 2 + len(writer.data), 'nested_entries': dynamic,
                          'scenario': case['scenarios'][query_index - 4]['scenario'] if kind == 6 else None})
    query_count = 11 + int(case['include_query2'])
    rounds = 17 + (3 if case['include_query2'] else 0)
    capture = 2 + int(case['source_dispatch']['action'] == 2)
    base = 2 + 4 + 2 + 2 * rounds + capture + 2 + (2 + query_count) + 2 * len(source['receipts'])
    budget_cases.append({
        'name': name,
        'base_entries_with_manual': base,
        'dynamic_typed_entries': sum(row['nested_entries'] for row in typed),
        'total_result_entries_with_manual': base + sum(row['nested_entries'] for row in typed),
        'total_typed_bytes': sum(row['bytes'] for row in typed),
        'typed_rows': typed,
    })
header += ['struct Sample { std::string_view name; std::span<const u8> source, target, plan, journal;', 'std::array<std::span<const u8>,8> after; };', 'inline constexpr Sample samples[] = {']
for index, row in enumerate(budget_cases):
    keys = [f'action_{action}_scenario_{scene}_step_{step}' for action in (1, 3) for scene, steps in ((1, 1), (2, 2), (3, 1)) for step in range(1, steps + 1)]
    header.append('{"' + row['name'] + '",kSample' + str(index) + '_source,kSample' + str(index) + '_target_first,kSample' + str(index) + '_plan,kSample' + str(index) + '_journal,{' + ','.join((f'kSample{index}_{key}' for key in keys)) + '}},')
header += ['};', '}']
save('world_migration_execution_schema2_multi_active_fixed.hpp', ('\n'.join(header) + '\n').encode())
require([{key: row[key] for key in settings['expected_budgets'][0]} for row in budget_cases] == settings['expected_budgets'], '独立字段或布局不满足固定契约')
lines = ['#pragma once', '#include <worldloom/kernel/world_migration_execution.hpp>', '#include <array>', 'namespace worldloom::tests::world_migration_execution_schema2_multi_active_budget_fixed {', 'using namespace kernel;', 'struct Row { u64 bytes, entries; u8 tag; u32 steps; };', 'struct Sample { u64 base, entries, bytes; std::array<Row,15> values; };', 'inline constexpr Sample samples[] = {']
for record in budget_cases:
    rows = []
    for value in record['typed_rows']:
        steps = 2 if value['scenario'] == 2 else 1
        rows.append('{%d,%d,%d,%d}' % (value['bytes'], value['nested_entries'], value['tag'], steps if value['tag'] == 4 else 0))
    require(len(rows) == 15, '独立字段或布局不满足固定契约')
    lines.append('{%d,%d,%d,{{%s}}},' % (record['base_entries_with_manual'], record['total_result_entries_with_manual'], record['total_typed_bytes'], ','.join(rows)))
lines += ['};', '}']
save('world_migration_execution_schema2_multi_active_budget_fixed.hpp', ('\n'.join(lines) + '\n').encode())
