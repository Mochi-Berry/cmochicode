"""MochiJIT (TurboJet) Tier-1 measurement: warm-up cost, trace-cache reuse,
   and the instrumentation cost against the plain AOT output."""
import os, subprocess, time, sys

ROOT = r'E:\cmgap'
CC = r'C:\Users\Administrator\AppData\Local\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.MCF.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\gcc.exe'
OUT = r'C:\tmp\mbjsct'
os.makedirs(OUT, exist_ok=True)
env = dict(os.environ, CC=CC)
MBJSC = os.path.join(ROOT, 'build', 'mbjsc.exe')
MBC = 'C:/tmp/mbjsct/tier.mbc'


def build(name, extra):
    exe = os.path.join(OUT, name + '.exe')
    r = subprocess.run([MBJSC, '--emit-exe'] + extra +
                       [os.path.join(ROOT, 'bench', 'tier.js'), '-o', exe],
                       cwd=ROOT, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        print('BUILD FAIL', name, r.stderr[-800:]); sys.exit(1)
    return exe


def run(exe, n=5):
    ts, out, err = [], '', ''
    for _ in range(n):
        t0 = time.perf_counter()
        r = subprocess.run([exe], capture_output=True, text=True)
        ts.append((time.perf_counter() - t0) * 1000)
        out, err = r.stdout, r.stderr
    ts.sort()
    return ts, out, err


if os.path.exists(MBC):
    os.remove(MBC)

plain = build('tier_plain', [])
jit = build('tier_jit', ['--jit', '--jit-stats', '--trace-cache', MBC])

t_p, out_p, _ = run(plain)
print(f'plain AOT (no --jit)         : best {t_p[0]:6.2f} ms  out={out_p.strip()}')

t_c, out_c, err_c = run(jit, 1)
print(f'JIT run #1 (cold, warms up) :      {t_c[0]:6.2f} ms  out={out_c.strip()}')
print('    ' + err_c.strip())

t_1, out_1, err_1 = run(jit, 1)
print(f'JIT run #2 (warm .mbc)      :      {t_1[0]:6.2f} ms  out={out_1.strip()}')
print('    ' + err_1.strip())

t_w, out_w, err_w = run(jit)
print(f'JIT best of 5 (warm .mbc)   : best {t_w[0]:6.2f} ms  out={out_w.strip()}')
print(f'cache size                  : {os.path.getsize(MBC)} bytes')
print()
print(f'instrumentation cost        : {t_w[0]/t_p[0]:.3f}x  (plain {t_p[0]:.2f} vs jit {t_w[0]:.2f} ms)')
print('outputs identical           :', out_p.strip() == out_c.strip() == out_w.strip())
