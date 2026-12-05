"""Regression harness: compile every examples/ and probe/ JS with mbjsc, run it,
and diff the output against node. No `expected/` directory -- node IS the oracle.

Usage:  python bench/regress.py [examples|probe|all]
"""
import os, subprocess, sys, time

ROOT = r'E:\cmgap'
CC = r'C:\Users\Administrator\AppData\Local\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.MCF.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\gcc.exe'
OUT = r'C:\tmp\mbjsct'
os.makedirs(OUT, exist_ok=True)
ENV = dict(os.environ, CC=CC)
MBJSC = os.path.join(ROOT, 'build', 'mbjsc.exe')


def norm(s):
    return s.replace('\r\n', '\n').replace('\r', '\n').strip()


def run_one(path):
    """returns (status, detail) where status in PASS|FAIL|CCFAIL|EMITFAIL|NOORACLE"""
    base = os.path.basename(path)[:-3]
    cfile = os.path.join(OUT, base + '.c')
    exe = os.path.join(OUT, base + '.exe')
    r = subprocess.run([MBJSC, path, '-o', cfile], cwd=ROOT, env=ENV,
                       capture_output=True, text=True, timeout=60)
    if r.returncode != 0:
        return 'EMITFAIL', r.stderr.strip()[-200:]
    c = subprocess.run([CC, '-std=c99', '-O2', '-s', '-I', 'runtime', cfile,
                        '-o', exe, '-lm'], cwd=ROOT, capture_output=True, text=True, timeout=120)
    if c.returncode != 0:
        return 'CCFAIL', c.stderr.strip()[-300:]
    # node is the oracle: give it a RELATIVE path (module resolution + cwd)
    n = subprocess.run(['node', os.path.relpath(path, ROOT)], cwd=ROOT,
                       capture_output=True, text=True, timeout=60)
    if n.returncode != 0:
        return 'NOORACLE', n.stderr.strip()[-200:]
    g = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=60)
    if norm(g.stdout) == norm(n.stdout):
        return 'PASS', norm(n.stdout)[:60]
    return 'FAIL', f'got={norm(g.stdout)[:70]!r} exp={norm(n.stdout)[:70]!r}'


def suite(name, paths):
    counts = {}
    fails = []
    for p in paths:
        try:
            st, detail = run_one(p)
        except subprocess.TimeoutExpired:
            st, detail = 'TIMEOUT', ''
        counts[st] = counts.get(st, 0, ) + 1
        if st not in ('PASS', 'NOORACLE'):
            fails.append(f'  {os.path.basename(p):32s} {st:9s} {detail}')
    total = len(paths)
    print(f'[{name}] {total} files: ' + ' '.join(f'{k}={v}' for k, v in sorted(counts.items())))
    for f in fails:
        print(f)
    return counts.get('PASS', 0), total


if __name__ == '__main__':
    which = (sys.argv[1] if len(sys.argv) > 1 else 'all')
    if which in ('examples', 'all'):
        ex = sorted(os.path.join(ROOT, 'examples', f)
                    for f in os.listdir(os.path.join(ROOT, 'examples')) if f.endswith('.js'))
        suite('examples', ex)
    if which in ('probe', 'all'):
        pr = sorted(os.path.join(ROOT, 'probe', f)
                    for f in os.listdir(os.path.join(ROOT, 'probe')) if f.endswith('.js'))
        suite('probe', pr)