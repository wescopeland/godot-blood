"""Build the native demo and check the binding in headless Godot."""

import argparse
import os
import platform
import plistlib
import re
import shutil
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

DEMO = Path(__file__).resolve().parent
PROJECT = DEMO / 'project'
TARGETS = {
    ('linux', 'x86_64'): ('Linux', 'libdemo.so', 'Demo.x86_64'),
    ('darwin', 'arm64'): ('macOS', 'libdemo.dylib', 'Demo.app'),
    ('windows', 'amd64'): ('Windows', 'demo.dll', 'Demo.exe'),
}


def godot(exe, cwd, *args, marker=None, expected=None):
    command = [exe, '--headless', '--verbose', '--fixed-fps', '60', *args]
    result = subprocess.run(command, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=120, encoding='utf-8', errors='replace')
    output = result.stdout
    print(output, flush=True)
    result.check_returncode()
    if marker and f'{marker} PASS' not in output.splitlines():
        raise SystemExit(f'Missing {marker} PASS')
    if expected and expected not in output.replace('\\', '/'):
        raise SystemExit(f'Missing diagnostic: {expected}')
    # The 4.7.2 editor also leaves one Node name in an empty project without extensions.
    diagnostics = output if marker else re.sub(r'^Orphan StringName: Node \(static: \d+, total: \d+\)$',
                                               '', output, flags=re.M)
    if re.search(r'leaked|crash|\borphan\b', diagnostics, re.I) or ('ERROR' in output and not expected):
        raise SystemExit('Unexpected Godot diagnostic')
    return output


def export_game(editor, preset, name):
    with TemporaryDirectory() as folder:
        dest = Path(folder) / name
        godot(editor, PROJECT, '--import')
        godot(editor, PROJECT, '--export-release', preset, dest)
        if preset == 'macOS':
            with (dest / 'Contents/Info.plist').open('rb') as info:
                dest = dest / 'Contents/MacOS' / plistlib.load(info)['CFBundleExecutable']
        godot(dest, folder, marker='DESKTOP')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--export', action='store_true', help='also build and run the release game')
    args = parser.parse_args()
    host = platform.system().lower(), platform.machine().lower()
    if host not in TARGETS:
        raise SystemExit(f'No demo target for {host}')
    preset, library, name = TARGETS[host]
    default = Path.home() / '.local/opt/godot/Godot_v4.7.2-stable_linux.x86_64'
    editor = os.getenv('GODOT') or shutil.which('godot') or default
    if os.name == 'posix':
        import resource
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    binary = PROJECT / 'bin' / library
    binary.parent.mkdir(exist_ok=True)
    subprocess.run(['blood', 'build', 'demo', '--emit', 'cdylib', '-o', binary], cwd=DEMO, check=True)
    extensions = PROJECT / '.godot/extension_list.cfg'
    extensions.parent.mkdir(exist_ok=True)
    extensions.write_text('res://demo.gdextension\n', encoding='utf-8', newline='\n')
    for script, diagnostic in [
        ('probe', None), ('scene', None),
        ('trap', 'trap: integer_overflow in demo:demo.BloodProbe.add at demo/demo.blood'),
        ('thread', 'belongs to another thread'),
    ]:
        output = godot(editor, PROJECT, '--script', f'res://{script}.gd',
                       marker=script.upper(), expected=diagnostic)
        if script == 'probe' and 'sin(0.5) = 0.479425538604203' not in output:
            raise SystemExit('Wrong startup result')
    if args.export:
        export_game(editor, preset, name)
    print('DEMO PASS')


if __name__ == '__main__':
    main()
