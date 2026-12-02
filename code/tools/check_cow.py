#!/usr/bin/env python3
"""Run COW kernel assertions in an isolated temporary build (WSL/Linux)."""
import argparse
import os
from pathlib import Path
import selectors
import shutil
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent


def boot(build_root, timeout):
    command = ['qemu-system-riscv64', '-machine', 'virt', '-m', '128M',
               '-nographic', '-monitor', 'none', '-bios', 'default',
               '-kernel', 'bin/ucore.img']
    proc = subprocess.Popen(command, cwd=build_root, stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    data = bytearray()
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    deadline = time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            for key, _ in selector.select(0.2):
                chunk = os.read(key.fileobj.fileno(), 65536)
                if chunk:
                    data.extend(chunk)
                else:
                    selector.unregister(key.fileobj)
            panic = max(data.find(b'kernel panic at'), data.find(b'user panic at'))
            if b'K> ' in data or (panic >= 0 and data[panic:].count(b'\n') >= 2):
                break
            if proc.poll() is not None:
                break
    finally:
        selector.close()
        if proc.poll() is None:
            proc.terminate()
        try:
            rest, _ = proc.communicate(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            rest, _ = proc.communicate()
        data.extend(rest or b'')
    return data.decode(errors='replace')


def run(logdir, timeout):
    with tempfile.TemporaryDirectory(prefix='lab5-cow-') as temp:
        root = Path(temp) / 'code'
        shutil.copytree(ROOT, root, ignore=shutil.ignore_patterns(
            '.git', '.vscode', '__pycache__', 'obj', 'bin'))
        shutil.copy2(root / 'tools' / 'test_cow.c', root / 'kern' / 'mm' / 'test_cow.c')
        init = root / 'kern' / 'init' / 'init.c'
        source = init.read_text(encoding='utf-8')
        hook = '    proc_init();'
        if source.count(hook) != 1:
            raise RuntimeError('could not locate the unique pre-proc_init test hook')
        source = source.replace(hook, '    extern void check_cow(void);\n'
                                     '    check_cow();\n' + hook, 1)
        init.write_text(source, encoding='utf-8')
        print('Building isolated COW kernel test...', flush=True)
        build = subprocess.run(['make', 'build-hello'], cwd=root,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (logdir / 'cow-build.log').write_bytes(build.stdout)
        if build.returncode:
            raise RuntimeError(f'build failed; see {logdir / "cow-build.log"}')
        output = boot(root, timeout)
        path = logdir / 'cow.log'
        path.write_text(output, encoding='utf-8')
        required = ['check_cow() succeeded.', 'hello pass.',
                    'all user-mode processes have quit.', 'init check memory pass.', 'K> ']
        missing = [marker for marker in required if marker not in output]
        if missing or 'kernel panic at' in output or 'user panic at' in output:
            raise RuntimeError(f'missing={missing}; see {path}')
        print('PASS COW kernel assertions, Hello, and resource reclamation', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--logs', type=Path, default=ROOT / 'obj' / 'cow-checks')
    parser.add_argument('--timeout', type=float, default=45)
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    try:
        run(args.logs.resolve(), args.timeout)
    except (RuntimeError, OSError) as exc:
        print(f'FAIL: {exc}', flush=True)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
