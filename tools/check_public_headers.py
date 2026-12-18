from pathlib import Path
import argparse
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def module_graph():
    text = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
    match = re.search(r'\bset\(WORLDLOOM_MODULES\s+([^()]*)\)', text)
    if match is None:
        raise ValueError('根CMake的模块声明无法解析')
    modules = match.group(1).split()
    if not modules or len(set(modules)) != len(modules):
        raise ValueError('模块声明为空或重复')
    graph = {module: [] for module in modules}
    for module, body in re.findall(r'target_link_libraries\(worldloom_(\w+)\s+(?:INTERFACE|PUBLIC)\s+([^)]*)\)', text):
        if module in graph:
            for dep in re.findall(r'\bworldloom_(\w+)\b', body):
                if dep not in graph[module]:
                    graph[module].append(dep)
    if any(child not in graph for children in graph.values() for child in children):
        raise ValueError('模块引用了未声明的WorldLoom依赖')
    return graph


def dependency_closure(graph, module, ancestors=()):
    if module in ancestors:
        raise ValueError('模块依赖存在循环')
    result = [module]
    for child in graph[module]:
        for value in dependency_closure(graph, child, (*ancestors, module)):
            if value not in result:
                result.append(value)
    return result


def main():
    parser = argparse.ArgumentParser(description='用GNU/Clang逐头检查C++20语法与模块包含边界')
    parser.add_argument('--output', type=Path, help='项目外部临时工作目录的父目录')
    parser.add_argument('--cxx', default='g++', help='GNU或Clang编译器路径/名称')
    args = parser.parse_args()
    parent = args.output.resolve() if args.output else Path(tempfile.gettempdir()).resolve()
    if parent.is_relative_to(ROOT) or not parent.is_dir():
        parser.error('临时工作目录的父目录须存在且位于项目外部')
    compiler_name = shutil.which(args.cxx)
    if compiler_name is None:
        parser.error('未找到指定GNU/Clang编译器')
    compiler = Path(compiler_name).resolve(strict=True)
    graph = module_graph()
    headers = [(module, path) for module in graph
        for path in sorted((ROOT / f'src/{module}/include').rglob('*.hpp'))]
    if not headers:
        raise ValueError('没有可检查的公开头')
    failures = 0
    with tempfile.TemporaryDirectory(prefix='worldloom-headers-', dir=parent) as directory:
        source = Path(directory) / 'header.cpp'
        version = subprocess.run([str(compiler), '--version'], cwd=ROOT, capture_output=True, timeout=30)
        if version.returncode != 0 or not any(word in version.stdout.lower() for word in [b'g++', b'gcc', b'clang']):
            raise ValueError('编译器未返回可识别的GNU/Clang版本')
        for module, header in headers:
            include = header.relative_to(ROOT / f'src/{module}/include').as_posix()
            if not re.fullmatch(r'worldloom/[A-Za-z0-9_/-]+\.hpp', include):
                raise ValueError('公开头包含路径含不支持的字符或未位于worldloom/命名目录')
            source.write_text('#include <' + include + '>\n', encoding='utf-8')
            argv = [str(compiler), '-std=c++20', '-UNDEBUG', '-Wall', '-Wextra', '-Wpedantic', '-fsyntax-only', '-pthread']
            for dependency in dependency_closure(graph, module):
                argv += ['-I', str(ROOT / f'src/{dependency}/include')]
            process = subprocess.run([*argv, str(source)], cwd=ROOT, capture_output=True, timeout=180)
            if process.returncode:
                failures += 1
                print(include, file=sys.stderr)
                sys.stderr.buffer.write(process.stdout + process.stderr)
    print(f'公开头检查：{len(headers)} 项，失败 {failures} 项。')
    return 1 if failures else 0


if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except (OSError, ValueError) as error:
        print(f'公开头检查失败: {error}', file=sys.stderr)
        raise SystemExit(1)
