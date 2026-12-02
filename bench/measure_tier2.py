"""Separate the two 'cold' effects: OS file-cache warming vs JIT Tier-1
   warm-up vs warm .mbc trace cache. Each measured independently."""
import os, subprocess, time, sys

ROOT = r'E:\cmgap'
CC = r'C:\Users\Administrator\AppData\Local\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.MCF.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\gcc.exe'
OUT = r'C:\tmp\mbjsct'
os.makedirs(OUT, exist_ok=True)
env = dict(os.environ, CC=CC)
MBJSC = os.path.join(ROOT, 'build', 'mbjsc.exe')
MBC = 'C:/tmp/mbjsct/tier.mbc'
SRC = os.path.join(ROOT, 'bench', 'tier.js')


def build(name, extra):
    exe = os.path.join(OUT, name + '.exe')
    r = subprocess.run([MBJSC, '--emit-exe'] + extra + [SRC, '-o', exe],
                       cwd=ROOT, env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-800:]
    return exe


def timeit(exe, n=7):
    ts, out = [], None
    for _ in range(n):
        t0 = time.perf_counter()
        r = subprocess.run([exe], capture_output=True, text=True)
        ts.append((time.perf_counter() - t0) * 1000)
        out = r.stdout
    return ts, out


if os.path.exists(MBC):
    os.remove(MBC)

# A: plain AOT, no JIT at all
tA, oA = timeit(build('m_plain', []))
print(f'A plain AOT (no --jit)      : cold {tA[0]:6.2f} ms | warm best {min(tA):6.2f} ms  n={len(tA)}')

# B: --jit WITHOUT a trace cache: isolates the JIT runtime's own warm-up
tB, oB = timeit(build('m_nocache', ['--jit', '--jit-stats']))
print(f'B --jit, no trace cache     : cold {tB[0]:6.2f} ms | warm best {min(tB):6.2f} ms')

# C: --jit WITH a cache that never exists: cold warm-up every run
tc, oc = timeit(build('m_coldcache', ['--jit', '--trace-cache', 'C:/tmp/mbjsct/never.mbc']), 3)
print(f'C --jit, absent cache       : cold {tc[0]:6.2f} ms | warm best {min(tc):6.2f} ms')

# D: cold cache -> warm cache
tj = build('m_warmcache', ['--jit', '--jit-stats', '--trace-cache', MBC])
if os.path.exists(MBC):
    os.remove(MBC)
tD1, oD1 = timeit(tj, 1)                       # first run: no cache exists yet
print(f'D1 --jit, cache created    : {tD1[0]:6.2f} ms  (cache size {os.path.getsize(MBC)} B)')
tD2, oD2 = timeit(tj, 7)
print(f'D2 --jit, warm .mbc cache  : cold {tD2[0]:6.2f} ms | warm best {min(tD2):6.2f} ms')

print()
print(f'plain warm best            : {min(tA):.2f} ms')
print(f'jit (no cache) warm best   : {min(tB):.2f} ms   -> {min(tB)/min(tA):.3f}x')
print(f'jit (trace cache) warm best: {min(tD2):.2f} ms  -> {min(tD2)/min(tA):.3f}x')
print('all outputs identical      :', oA.strip() == oB.strip() == oc.strip() == oD1.strip() == oD2.strip())
