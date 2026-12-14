#!/usr/bin/env python3
"""Build and run additional user-process checks under QEMU (run in WSL/Linux)."""
import argparse
import os
from pathlib import Path
import selectors
import subprocess
import time

ROOT = Path(__file__).resolve().parent.parent
EXPECTED = {
    'hello': ['Hello world!!.', 'I am process 2.', 'hello pass.'],
    # 输出按字符发起系统调用，并发子进程的行可能交错；只匹配创建孩子之前的首行。
    'forktree': ["0002: I am ''"],
    'waitkill': ['kill parent ok.', 'kill child1 ok.'],
    'exectest': ['exectest pass.'],
    'forkoom': ['forkoom: allocation failed cleanly', 'forkoom pass.'],
    'priority': ['sched result:', 'main: wait pids over'],
    'schedbench': ['schedbench pass.'],
    'fairshare': ['fairshare pass.'],
    'prioritycheck': ['prioritycheck pass.'],
}

def run(program, logdir, timeout, make_options=()):
    print(f'Building/running {program}...', flush=True)
    build = subprocess.run(['make', '-j4', f'build-{program}', *make_options], cwd=ROOT,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (logdir / f'{program}-build.log').write_bytes(build.stdout)
    if build.returncode:
        raise RuntimeError(f'{program}: build failed; see {logdir / (program + "-build.log")}')
    command = ['qemu-system-riscv64', '-machine', 'virt', '-m', '128M',
               '-nographic', '-monitor', 'none', '-bios', 'default',
               '-kernel', 'bin/ucore.img']
    proc = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    data = bytearray()
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    deadline = time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            events = selector.select(0.2)
            for key, _ in events:
                chunk = os.read(key.fileobj.fileno(), 65536)
                if chunk:
                    data.extend(chunk)
                else:
                    selector.unregister(key.fileobj)
            if b'K> ' in data or b'kernel panic at' in data or b'user panic at' in data:
                break
            if proc.poll() is not None:
                rest = proc.stdout.read()
                if rest: data.extend(rest)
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
    text = data.decode(errors='replace')
    path = logdir / f'{program}.log'
    path.write_text(text, encoding='utf-8')
    required = EXPECTED[program] + ['all user-mode processes have quit.',
                                    'init check memory pass.', 'K> ']
    missing = [line for line in required if line not in text]
    if missing or 'kernel panic at' in text or 'user panic at' in text:
        raise RuntimeError(f'{program}: missing={missing}; see {path}')
    print(f'PASS {program}: user execution and resource reclamation', flush=True)
    return text

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('programs', nargs='*', choices=list(EXPECTED))
    parser.add_argument('--logs', type=Path, default=ROOT / 'obj' / 'user-checks')
    parser.add_argument('--timeout', type=float, default=45)
    parser.add_argument('--scheduler', default='stride',
                        choices=['rr', 'stride', 'fifo', 'sjf', 'priority', 'cfs'])
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    programs = args.programs or ['hello', 'forktree', 'waitkill', 'exectest', 'forkoom']
    try:
        for program in programs:
            run(program, args.logs, args.timeout, [f'SCHED={args.scheduler}'])
    except (RuntimeError, OSError) as exc:
        print(f'FAIL: {exc}', flush=True)
        return 1
    finally:
        # 验证结束后恢复默认 Stride + priority 演示。
        restore = subprocess.run(['make', '-j4', 'build-priority', 'SCHED=stride'], cwd=ROOT,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (args.logs / 'restore-priority-build.log').write_bytes(restore.stdout)
    if restore.returncode:
        print('FAIL: could not restore the default Stride/priority image')
        return 1
    print(f'All {len(programs)} additional checks passed.', flush=True)
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
