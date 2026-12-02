# Makefile — build the cmochi native JS->C compiler (C99 pipeline).
#
#   make            -> cmochi.exe (the compiler)
#   make app APPSRC=examples/hello.js
#   make check      -> transpile + compile + run all examples
#
CC      = gcc
CFLAGS  = -std=c99 -Wall -Wextra -O2 -I ccompiler -I runtime
UNAME_S := $(shell uname -s 2>/dev/null)
ifeq ($(UNAME_S),Linux)
DL_LIBS = -ldl
else
DL_LIBS =
endif
# The expression emitter is split into focused modules (see emit_expr_parts.h).
EXPR_SRCS = ccompiler/emit_expr_core.c ccompiler/emit_expr_bin.c \
            ccompiler/emit_expr_assign.c ccompiler/emit_expr_data.c \
            ccompiler/emit_expr_closure.c ccompiler/emit_expr_array.c \
            ccompiler/emit_expr_call.c ccompiler/emit_expr_dispatch.c

# The parser, IR and statement emitter are split into focused modules too.
PARSE_SRCS = ccompiler/parse_token.c ccompiler/parse_expr.c \
             ccompiler/parse_decl.c ccompiler/parse_stmt.c
IR_SRCS    = ccompiler/ir_env.c ccompiler/ir_type.c ccompiler/ir_shape.c \
             ccompiler/ir_params.c ccompiler/ir_escape.c
STMT_SRCS  = ccompiler/emit_stmt_prepass.c ccompiler/emit_stmt_decl.c \
             ccompiler/emit_stmt_flow.c ccompiler/emit_stmt_dispatch.c
HELP_SRCS  = ccompiler/emit_buf.c ccompiler/emit_lines.c ccompiler/emit_coerce.c \
             ccompiler/emit_print.c ccompiler/emit_cstr.c

CSRC    = ccompiler/main.c ccompiler/lex.c $(PARSE_SRCS) $(IR_SRCS) \
          ccompiler/emit.c $(HELP_SRCS) ccompiler/emit_ffi.c \
          $(EXPR_SRCS) $(STMT_SRCS) ccompiler/emit_class.c

cmochi: $(CSRC) ccompiler/cmochi.h ccompiler/emit_internal.h \
        ccompiler/emit_expr_parts.h ccompiler/parse_parts.h \
        ccompiler/ir_parts.h ccompiler/emit_stmt_parts.h ccompiler/emit_helpers_parts.h \
        runtime/cmochicode_rt.h runtime/cmochi_ffi.h cmochicode.ico
	@if command -v windres >/dev/null 2>&1; then \
	  mkdir -p build && \
	  echo "  windres: cmochicode.ico -> build/icon.o"; \
	  windres -i cmochicode.rc -o build/icon.o && \
	  $(CC) $(CFLAGS) -o cmochi.exe $(CSRC) build/icon.o; \
	else \
	  echo "  (no windres: building without the embedded icon)"; \
	  $(CC) $(CFLAGS) -o cmochi.exe $(CSRC); \
	fi

# MochiBerry native module (TGPM layout):
#   mochi_modules/src/cmochicode.c -> mochi_modules/lib/cmochicode_x86_64.dll
MODULE = mochi_modules/lib/cmochicode_x86_64.dll
ENGINE_INC ?= E:/bcf/mochiberry

module: $(MODULE)

$(MODULE): mochi_modules/src/cmochicode.c $(CSRC) mochi_modules/include/cmochicode.h
	@mkdir -p mochi_modules/lib
	$(CC) -shared -O2 -o $@ mochi_modules/src/cmochicode.c \
	    ccompiler/lex.c $(PARSE_SRCS) $(IR_SRCS) \
	    ccompiler/emit.c $(HELP_SRCS) ccompiler/emit_ffi.c \
	    $(EXPR_SRCS) $(STMT_SRCS) ccompiler/emit_class.c \
	    -Iccompiler -Iruntime -Imochi_modules/include -I$(ENGINE_INC) -IE:/sevm/native

# Transpile one example and compile the result to a native binary.
app: cmochi
	@if [ -z "$(APPSRC)" ]; then echo "usage: make app APPSRC=examples/hello.js"; exit 1; fi
	./cmochi.exe $(APPSRC) -o build/$(basename $(notdir $(APPSRC))).c
	$(CC) -std=c99 -O2 -s -I runtime build/$(basename $(notdir $(APPSRC))).c -o build/$(basename $(notdir $(APPSRC))).exe -lm $(DL_LIBS)

check: cmochi
	@mkdir -p build
	@for f in examples/*.js; do \
	  name=$$(basename $$f .js); \
	  echo "== $$name =="; \
	  ./cmochi.exe $$f -o build/$$name.c || exit 1; \
	  $(CC) -std=c99 -O2 -s -I runtime build/$$name.c -o build/$$name.exe -lm $(DL_LIBS) || exit 1; \
	done
	@echo "OK: all examples transpiled + compiled."

ffi-demo:
	@mkdir -p build
	$(CC) -shared -O2 -o build/demoffi.dll examples/native/demoffi.c

clean:
	rm -f cmochi.exe build/*.c build/*.exe build/demoffi.dll

.PHONY: module app check ffi-demo clean
