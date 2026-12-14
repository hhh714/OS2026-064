#!/usr/bin/env python3
"""Run real QEMU workloads and scheduler boundary checks; retain logs and CSV metrics."""
import argparse
import csv
import json
from pathlib import Path
import re
import subprocess
from check_user_programs import ROOT, run

ALGORITHMS = ['rr', 'stride', 'fifo', 'sjf', 'priority', 'cfs']
NAMES = {a: f'{a}_scheduler' for a in ALGORITHMS}
NAMES['rr'] = 'RR_scheduler'
ROW = re.compile(r'BENCH (\w+) job=(\d+) response=(\d+) wait=(\d+) '
                 r'turnaround=(\d+) cpu=(\d+) dispatch=(\d+)')

def check_banner(text, algorithm):
    if f'sched class: {NAMES[algorithm]}' not in text:
        raise RuntimeError(f'{algorithm}: wrong scheduler image (stale build?)')

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--algorithms', nargs='+', choices=ALGORITHMS, default=ALGORITHMS)
    parser.add_argument('--logs', type=Path, default=ROOT.parent / 'validation' / 'schedulers')
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    rows, shares = [], {}
    try:
        unit_dir = args.logs / 'selftest'
        unit_dir.mkdir(exist_ok=True)
        text = run('hello', unit_dir, 30, ['SCHED=stride', 'SELFTEST=1'])
        check_banner(text, 'stride')
        if '[Sched selftest] ALL PASS' not in text:
            raise RuntimeError('scheduler boundary checks did not complete')
        print('PASS all scheduler boundary checks', flush=True)

        for algorithm in args.algorithms:
            print(f'=== Scheduler: {algorithm} ===', flush=True)
            logdir = args.logs / algorithm
            logdir.mkdir(exist_ok=True)
            options = [f'SCHED={algorithm}', 'SELFTEST=0']
            text = run('schedbench', logdir, 30, options)
            check_banner(text, algorithm)
            found = ROW.findall(text)
            if len(found) != 15:
                raise RuntimeError(f'{algorithm}: expected 15 complete benchmark rows, got {len(found)}')
            for scenario, job, response, waiting, turnaround, cpu, dispatches in found:
                row = dict(algorithm=algorithm, scenario=scenario, job=int(job),
                           response_ms=int(response), waiting_ms=int(waiting),
                           turnaround_ms=int(turnaround), cpu_ms=int(cpu), dispatches=int(dispatches))
                if row['turnaround_ms'] != row['waiting_ms'] + row['cpu_ms']:
                    raise RuntimeError(f'inconsistent accounting: {row}')
                rows.append(row)
            for program in ['hello', 'exectest']:
                text = run(program, logdir, 30, options)
                check_banner(text, algorithm)
            if algorithm in ['rr', 'stride', 'cfs', 'priority']:
                text = run('fairshare', logdir, 30, options)
                check_banner(text, algorithm)
                values = [(int(w), int(n)) for w, n in re.findall(r'SHARE weight=(\d+) cpu_ticks=(\d+)', text)]
                if [w for w, n in values] != [1, 2, 3, 4, 5]:
                    raise RuntimeError(f'{algorithm}: missing CPU share measurements')
                total = sum(n for w, n in values)
                if not 390 <= total <= 410:
                    raise RuntimeError(f'{algorithm}: measured {total} ticks, expected about 400')
                for weight, count in values:
                    if algorithm == 'priority':
                        expected = total if weight == 5 else 0
                    else:
                        expected = total / 5 if algorithm == 'rr' else total * weight / 15
                    if abs(count - expected) > max(8, expected * .20):
                        raise RuntimeError(f'{algorithm}: weight {weight}, got {count}, expected about {expected:.1f}')
                shares[algorithm] = dict(values)
                print(f'PASS {algorithm} measured CPU shares: {values}', flush=True)
                for program in ['waitkill', 'forkoom']:
                    text = run(program, logdir, 45, options)
                    check_banner(text, algorithm)
            if algorithm == 'priority':
                text = run('prioritycheck', logdir, 30, options)
                check_banner(text, algorithm)
            if algorithm == 'stride':
                for program in ['priority', 'forktree']:
                    text = run(program, logdir, 30, options)
                    check_banner(text, algorithm)

        # 同一批已知长度作业，SJF 应比 FIFO 的长任务挡路现象少。
        means = {}
        for algorithm in args.algorithms:
            selected = [r for r in rows if r['algorithm'] == algorithm and r['scenario'] == 'mixed']
            means[algorithm] = sum(r['waiting_ms'] for r in selected) / len(selected)
        if 'sjf' in means and 'fifo' in means and not means['sjf'] < means['fifo']:
            raise RuntimeError(f'SJF did not improve mixed-job waiting time: {means}')
        print('Mixed-job average waiting time (ms):', means, flush=True)
    except (RuntimeError, OSError) as exc:
        print(f'FAIL: {exc}', flush=True)
        return 1
    finally:
        if rows:
            with (args.logs / 'benchmark.csv').open('w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, fieldnames=list(rows[0]))
                writer.writeheader()
                writer.writerows(rows)
        (args.logs / 'cpu-shares.json').write_text(json.dumps(shares, indent=2), encoding='utf-8')
        restore = subprocess.run(['make', '-j4', 'SCHED=stride', 'SELFTEST=0'], cwd=ROOT,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (args.logs / 'restore-default-build.log').write_bytes(restore.stdout)
    if restore.returncode:
        print('FAIL: could not restore default Stride/priority image', flush=True)
        return 1
    print(f'PASS all {len(args.algorithms)} schedulers; logs and metrics: {args.logs}', flush=True)
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
