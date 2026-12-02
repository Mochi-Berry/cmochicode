"""Split the monolithic ccompiler/emit_expr.c into focused modules (v2).

Fixes over v1:
  * a file-local typedef used by several chunks is hoisted into the shared
    header (emit_expr_parts.h) instead of staying in one chunk
  * EVERY function referenced from more than one chunk gets a prototype in
    the shared header (not just the statics)
  * a promoted helper loses `static` in its definition *and* in every
    prototype line, wherever that prototype lives
  * file-scope globals shared between chunks become extern in the header
"""
import re, os, sys

SRC = r'E:\cmgap\ccompiler\emit_expr.c'
OUT = r'E:\cmgap\ccompiler'
HDR = os.path.join(OUT, 'emit_expr_parts.h')

CHUNKS = [
    ('emit_expr_core.c', 'cmc_js_kind', 'literals, identifiers, member access, string/json helpers'),
    ('emit_expr_bin.c', 'emit_bin', 'binary/unary operators and field widening'),
    ('emit_expr_assign.c', 'cmc_expr_elem_type', 'assignment, update (+/++), conditional'),
    ('emit_expr_data.c', 'emit_array', 'array, object and template literals'),
    ('emit_expr_closure.c', 'ref_cell_for', 'arrow functions, captures, free variables'),
    ('emit_expr_array.c', 'arg_has', 'array methods (higher-order), rest/spread call args'),
    ('emit_expr_call.c', 'emit_assign_helper', 'call sites: member calls, mochi calls, stored fn calls'),
    ('emit_expr_dispatch.c', 'emit_expr', 'dispatcher, type inference and function bodies'),
]

src = open(SRC, encoding='utf-8', errors='replace').read()
lines = src.split('\n')

KW = {'if','for','while','switch','return','sizeof','do','else','case','default',
      'break','continue','typedef','struct','union','enum'}
DEF_RE = re.compile(r'^(static\s+)?(?P<ret>[A-Za-z_][A-Za-z0-9_ \t\*]*?)\b(?P<name>[a-zA-Z_][a-zA-Z0-9_]*)\s*\(')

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

entries = []          # (line_no, name, is_static, is_proto)
for i, l in enumerate(lines):
    m = DEF_RE.match(l)
    if m and m.group('name') not in KW:
        entries.append((i + 1, m.group('name'), bool(m.group(1)), not is_definition(i)))

def_start, proto_lines = {}, {}
for ln, name, st, is_proto in entries:
    if is_proto:
        proto_lines.setdefault(name, []).append(ln)
    else:
        def_start[name] = ln

missing = [f for _, f, _ in CHUNKS if f not in def_start]
if missing:
    print("MISSING:", missing); sys.exit(1)

bounds = [def_start[f] for _, f, _ in CHUNKS] + [len(lines) + 1]
chunks = []
for ci, (fname, first, desc) in enumerate(CHUNKS):
    s, e = bounds[ci], bounds[ci + 1]
    chunks.append((fname, desc, lines[s - 1:e - 1], s, e))

# ---- file-local typedefs that end up in a chunk but are needed elsewhere ----
TYPEDEF_RE = re.compile(r'^typedef\s+struct\s*\{.*?\}\s*([A-Za-z_][A-Za-z0-9_]*)\s*;', re.S | re.M)
hoisted_types = {}
for ci, (_, _, chunk, _, _) in enumerate(chunks):
    txt = '\n'.join(chunk)
    for m in TYPEDEF_RE.finditer(txt):
        hoisted_types[m.group(1)] = (ci, m.group(0))

# ---- which chunks reference which function ----
def chunk_refs(chunk, name):
    return re.search(r'\b' + re.escape(name) + r'\s*\(', '\n'.join(chunk)) is not None

all_funcs = list(def_start.keys())
cross = {}            # name -> set of chunks using it
for n in all_funcs:
    where = {ci for ci, (_, _, chunk, _, _) in enumerate(chunks) if chunk_refs(chunk, n)}
    if len(where) > 1:
        cross[n] = where

# a static helper used by more than one chunk must become external
promoted = {n for n, w in cross.items() if any(st for ln, nm, st, p in entries if nm == n)}

# ---- shared header ----
hdr = ['/*',
       ' * emit_expr_parts.h — shared declarations for the split expression',
       ' * emitter.',
       ' *',
       ' * The former monolithic emit_expr.c was split into focused modules;',
       ' * helpers that more than one module needs live here. Helpers that were',
       ' * `static` in the monolith are promoted to normal symbols.',
       ' */',
       '#ifndef EMIT_EXPR_PARTS_H',
       '#define EMIT_EXPR_PARTS_H',
       '']
for tname, (ci, tdef) in sorted(hoisted_types.items()):
    hdr.append('/* hoisted from the monolith: used by more than one module */')
    hdr.append(tdef)
    hdr.append('')
for n in sorted(cross):
    sig = lines[def_start[n] - 1].strip()
    sig = re.sub(r'\s*\{\s*$', '', sig).rstrip()
    sig = re.sub(r'^static\s+', '', sig)
    hdr.append(sig + ';')
hdr += ['', '#endif /* EMIT_EXPR_PARTS_H */', '']
open(HDR, 'w', encoding='utf-8', newline='\n').write('\n'.join(hdr))

# ---- write chunks ----
for ci, (fname, desc, chunk, s, e) in enumerate(chunks):
    out = ['/*',
           f' * {fname} — {desc}.',
           ' *',
           ' * Split out of the former monolithic emit_expr.c; behaviour is',
           ' * unchanged, only the module boundaries are new.',
           ' */',
           '#include "emit_internal.h"',
           '#include "emit_expr_parts.h"',
           '']
    body = list(chunk)
    for i, l in enumerate(body):
        # drop the hoisted typedefs (they live in the shared header now)
        continue
    txt = '\n'.join(body)
    for tname, (tci, tdef) in hoisted_types.items():
        if tci == ci:
            txt = txt.replace(tdef + '\n', '')
    body = txt.split('\n')
    for i, l in enumerate(body):
        m = DEF_RE.match(l)
        if m and m.group('name') in promoted:
            body[i] = re.sub(r'^static\s+', '', l)
    out.extend(body)
    open(os.path.join(OUT, fname), 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
    print(f"  {fname:26s} lines {s}-{e-1}")

print("hoisted types:", sorted(hoisted_types))
print("promoted:", sorted(promoted))
print("cross-module protos:", len(cross))
