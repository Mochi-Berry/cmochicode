"""Split the monolithic ccompiler/emit_expr.c into focused modules.

Chunking is done by *line range*: the first function of each chunk marks its
start line; the chunk runs to the next chunk's start. A `static` helper
referenced from more than one chunk is promoted to a normal symbol and
declared in emit_expr_parts.h.
"""
import re, os, sys

SRC = r'E:\cmgap\ccompiler\emit_expr.c'
OUT = r'E:\cmgap\ccompiler'
HDR = os.path.join(OUT, 'emit_expr_parts.h')

# (file, first_function_name, description)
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

KW = {'if','for','while','switch','return','sizeof','do','else','case','default','break','continue'}
DEF_RE = re.compile(r'^(static\s+)?(?P<ret>[A-Za-z_][A-Za-z0-9_ \t\*]*?)\b(?P<name>[a-zA-Z_][a-zA-Z0-9_]*)\s*\(')
entries = []
for i, l in enumerate(lines):
    m = DEF_RE.match(l)
    if m:
        if m.group('name') not in KW:
            entries.append((i + 1, m.group('name'), bool(m.group(1))))

def is_definition(i):
    """A definition has a '{' on its own line or the next non-empty line,
    and is not a prototype (which ends in ';' first)."""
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

def_start = {}
for ln, name, st in entries:
    if is_definition(ln - 1):
        def_start[name] = ln

missing = [f for _, f, _ in CHUNKS if f not in def_start]
if missing:
    print("MISSING:", missing); sys.exit(1)

bounds = [def_start[f] for _, f, _ in CHUNKS] + [len(lines) + 1]

chunks = []
for ci, (fname, first, desc) in enumerate(CHUNKS):
    s, e = bounds[ci], bounds[ci + 1]
    chunks.append((fname, desc, lines[s - 1:e - 1], s, e))

def chunk_refs(chunk, name):
    return re.search(r'\b' + re.escape(name) + r'\s*\(', '\n'.join(chunk)) is not None

static_names = sorted({n for _, n, st in entries if st and n in def_start})
promoted = set()
for n in static_names:
    where = [ci for ci, (_, _, chunk, _, _) in enumerate(chunks) if chunk_refs(chunk, n)]
    if len(where) > 1:
        promoted.add(n)

hdr = ['/*',
       ' * emit_expr_parts.h — cross-module prototypes for the split expression',
       ' * emitter. Each emit_expr_*.c includes this; helpers used by more than',
       ' * one module are promoted from static to normal symbols.',
       ' */',
       '#ifndef EMIT_EXPR_PARTS_H',
       '#define EMIT_EXPR_PARTS_H',
       '']
for n in sorted(promoted):
    sig = lines[def_start[n] - 1].strip()
    sig = re.sub(r'\s*\{\s*$', '', sig).rstrip()
    sig = re.sub(r'^static\s+', '', sig)
    hdr.append(sig + ';')
hdr += ['', '#endif /* EMIT_EXPR_PARTS_H */', '']
open(HDR, 'w', encoding='utf-8', newline='\n').write('\n'.join(hdr))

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
        m = DEF_RE.match(l)
        if m and m.group('name') in promoted and '{' in l:
            body[i] = re.sub(r'^static\s+', '', l)
    out.extend(body)
    open(os.path.join(OUT, fname), 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
    print(f"  {fname:26s} lines {s}-{e-1}")

print("promoted:", sorted(promoted))
print("header:", HDR)
