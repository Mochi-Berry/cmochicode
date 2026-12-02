"""Apply the generic module splitter to the remaining monoliths."""
import sys, os
sys.path.insert(0, r'E:\cmgap')
from split_mod import split

CC = r'E:\cmgap\ccompiler'

jobs = [
    (os.path.join(CC, 'parse.c'), 'parse_parts.h', [
        ('parse_token.c',  'new_node',   'token helpers and operator precedence'),
        ('parse_expr.c',   'parse_arrow_params', 'expressions: primary, postfix, prefix, arrow'),
        ('parse_decl.c',   'parse_binding_target', 'declarations: binding targets, var/let/const'),
        ('parse_stmt.c',   'parse_block', 'statements: blocks, for, dispatch, program entry'),
    ]),
    (os.path.join(CC, 'ir.c'), 'ir_parts.h', [
        ('ir_env.c',    'cmc_env_init', 'the environment / scope chain'),
        ('ir_type.c',   'cmc_is_numeric', 'type promotion and type names'),
        ('ir_shape.c',  'shape_sig', 'object shape registry (fields, promotion, reorder)'),
        ('ir_params.c', 'cmc_param_shapes_reset', 'parameter shape/type inference'),
        ('ir_escape.c', 'uses_as_arg', 'escape analysis'),
    ]),
    (os.path.join(CC, 'emit_stmt.c'), 'emit_stmt_parts.h', [
        ('emit_stmt_prepass.c',  'uninit_record', 'pre-passes: uninitialised-var resolution, int64 accumulators, volatile'),
        ('emit_stmt_decl.c',     'dst_obj', 'declarations: destructuring, var/let/const'),
        ('emit_stmt_flow.c',     'emit_if', 'control flow: if/while/for/for-in/for-of/switch'),
        ('emit_stmt_dispatch.c', 'emit_stmt', 'statement dispatcher'),
    ]),
    (os.path.join(CC, 'emit_helpers.c'), 'emit_helpers_parts.h', [
        ('emit_buf.c',    'b_init', 'growable buffers'),
        ('emit_lines.c',  'e_line', 'emitter output helpers and C literals'),
        ('emit_coerce.c', 'arrget_split', 'coercion: number/string/bool/box, array element access'),
        ('emit_print.c',  'farg_push', 'console.log folding and argument formatting'),
        ('emit_cstr.c',   'cstr_set', 'C string literal collection'),
    ]),
]

for src, header, chunks in jobs:
    res = split(src, chunks, header)
    print(f"{os.path.basename(src):18s} -> {len(res['written'])} module(s), "
          f"{res['cross']} cross protos, promoted={res['promoted']}, hoisted={res['hoisted']}")
    for f, n in res['written']:
        print(f"     {f:26s} {n:5d} lines")
    print()
