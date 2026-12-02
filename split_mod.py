"""Generic module splitter for the cmochicode / mbjsc sources.

Usage (as a library):
    import split_mod
    split_mod.split(
        src=r'E:\cmgap\ccompiler\parse.c',
        chunks=[('parse_expr.c', 'parse_primary', 'expression parsing'), ...],
        header='parse_parts.h',
    )

Mechanics (same as the emit_expr split):
  * chunk boundaries are the definition lines of the listed anchor functions
  * a `static` helper used by more than one chunk is promoted to external
  * every cross-chunk function gets a prototype in the shared header
  * a file-local typedef needed by several chunks is hoisted into it
"""
import re, os

KW = {'if','for','while','switch','return','sizeof','do','else','case','default',
      'break','continue','typedef','struct','union','enum'}
DEF_RE = re.compile(r'^(static\s+)?(?P<ret>[A-Za-z_][A-Za-z0-9_ \t\*]*?)\b(?P<name>[a-zA-Z_][a-zA-Z0-9_]*)\s*\(')
TYPEDEF_RE = re.compile(r'^typedef\s+struct\s*([A-Za-z_][A-Za-z0-9_]*\s*)?\{.*?\}\s*([A-Za-z_][A-Za-z0-9_]*)\s*;', re.S | re.M)


def split(src, chunks, header, outdir=None, banner=None, include_guard=None, extra_includes=None):
    """chunks: list of (new_file, anchor_function, description)."""
    outdir = outdir or os.path.dirname(src)
    text = open(src, encoding='utf-8', errors='replace').read()
    lines = text.split('\n')

    def is_definition(i):
        l = lines[i]
        if l.rstrip().endswith(';'):
            return False
        if '{' in l:
            return True
        for j in range(i + 1, min(i + 4, len(lines))):
            if not lines[j].strip():
                continue
            if '{' in lines[j]:
                return True
            if ';' in lines[j]:
                return False
            break
        return False

    entries = []
    for i, l in enumerate(lines):
        m = DEF_RE.match(l)
        if m and m.group('name') not in KW:
            entries.append((i + 1, m.group('name'), bool(m.group(1)), not is_definition(i)))

    def_start = {}
    for ln, name, st, is_proto in entries:
        if not is_proto:
            def_start[name] = ln

    missing = [a for _, a, _ in chunks if a not in def_start]
    if missing:
        raise SystemExit(f"anchor functions not found in {src}: {missing}")

    bounds = [def_start[a] for _, a, _ in chunks] + [len(lines) + 1]
    first_ln = bounds[0]
    preamble = lines[:first_ln - 1]   # includes / typedefs before the first function
    bodies = []
    for ci in range(len(chunks)):
        s, e = bounds[ci], bounds[ci + 1]
        b = lines[s - 1:e - 1]
        if ci == 0:
            b = preamble + b
        bodies.append(b)

    def refs(chunk, name):
        return re.search(r'\b' + re.escape(name) + r'\s*\(', '\n'.join(chunk)) is not None

    cross = {}
    for n in def_start:
        where = {ci for ci, b in enumerate(bodies) if refs(b, n)}
        if len(where) > 1:
            cross[n] = where
    promoted = {n for n in cross
                if any(st for ln, nm, st, p in entries if nm == n)}

    hoisted = {}
    for ci, b in enumerate(bodies):
        for m in TYPEDEF_RE.finditer('\n'.join(b)):
            hoisted[m.group(2)] = (ci, m.group(0))

    # file-scope globals in the preamble that other chunks touch become extern
    GLOBAL_RE = re.compile(
        r'^(static\s+)?(?P<type>[A-Za-z_][A-Za-z0-9_]*\s+\**)(?P<name>[A-Za-z_][A-Za-z0-9_]*)'
        r'(?P<arr>\[[^\]]*\])?\s*(=\s*[^;]+)?;')
    globals_shared = {}
    body_txt = ['\n'.join(b) for b in bodies]
    for ci, b in enumerate(bodies):
        for i, l in enumerate(b):
            m = GLOBAL_RE.match(l)              # zero-indent file-scope declaration
            if not m or m.group('type').strip() in ('return', 'typedef', 'sizeof'):
                continue
            gname = m.group('name')
            if body_txt[ci].count(gname) == 0:
                continue
            used_elsewhere = any(
                ci != cj and re.search(r'\b' + re.escape(gname) + r'\b', body_txt[cj])
                for cj in range(len(bodies)))
            if used_elsewhere:
                globals_shared[gname] = (m.group('type').strip(), m.group('arr') or '',
                                         m.group(1) or '')
                if m.group(1):
                    b[i] = re.sub(r'^static\s+', '', l)

    hpath = os.path.join(outdir, header)
    guard = include_guard or (header.replace('.', '_').upper() + '_')
    hdr = ['/*',
           f' * {header} — shared declarations for the split modules.',
           ' *',
           ' * Helpers used by more than one module live here; helpers that were',
           ' * `static` in the monolith are promoted to normal symbols.',
           ' */',
           f'#ifndef {guard}',
           f'#define {guard}',
           '']
    for tname, (ci, tdef) in sorted(hoisted.items()):
        hdr.append('/* hoisted from the monolith: used by more than one module */')
        hdr.append(tdef)
        hdr.append('')
    for gname, (gtype, garr, _) in sorted(globals_shared.items()):
        hdr.append(f'extern {gtype} {gname}{garr};')
    for n in sorted(cross):
        sig = lines[def_start[n] - 1].strip()
        if '{' in sig:                    # one-liner: keep the signature only
            sig = sig.split('{', 1)[0].strip()
        else:
            sig = re.sub(r'\s*\{\s*$', '', sig).rstrip()
        sig = re.sub(r'^static\s+', '', sig)
        hdr.append(sig + ';')
    hdr += ['', f'#endif /* {guard} */', '']
    open(hpath, 'w', encoding='utf-8', newline='\n').write('\n'.join(hdr))

    written = []
    for ci, (fname, anchor, desc) in enumerate(chunks):
        out = ['/*',
               f' * {fname} — {desc}.',
               ' *',
               ' * Split out of the former monolithic ' + os.path.basename(src) + ';',
               ' * behaviour is unchanged, only the module boundaries are new.',
               ' */',
               '#include "emit_internal.h"' if os.path.basename(src).startswith('emit') else '#include "cmochi.h"',
               f'#include "{header}"',]
        for inc in (extra_includes or []):
            out.append(inc)
        out.append('')
        txt = '\n'.join(bodies[ci])
        for tname, (tci, tdef) in hoisted.items():
            if tci == ci:
                txt = txt.replace(tdef + '\n', '')
        body = txt.split('\n')
        for i, l in enumerate(body):
            m = DEF_RE.match(l)
            if m and m.group('name') in promoted:
                body[i] = re.sub(r'^static\s+', '', l)
        out.extend(body)
        p = os.path.join(outdir, fname)
        open(p, 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
        written.append((fname, sum(1 for _ in open(p, encoding='utf-8'))))

    return {'header': hpath, 'written': written, 'promoted': sorted(promoted),
            'cross': len(cross), 'hoisted': sorted(hoisted)}
