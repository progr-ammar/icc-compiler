# ICC (ITU Compiler Collection) — Phases 2-7 build (front end, IR Builder, Optimizer 1, CodeGen 1 and 2,
# Optimizer 2)
#
#   make              build bin/icc (the CLI)
#   make tests        build all unit-test executables into build/
#   make test         build and run all unit-test suites
#   make integration  run bin/icc on the samples and verify every .lex/.ast/.sym/.ir/.opt1.ir/.cg1.asm/.cg2.asm/
#                     .opt2.asm it writes
#   make check        test + integration
#   make clean        remove build/ and generated binaries
#
# Works with GNU make from Git Bash / MSYS (`make`) and with MinGW's
# `mingw32-make` when a POSIX sh is on PATH. Run from the repository root.

CXX      ?= g++
CXXFLAGS := -std=c++17 -Wall -Wextra -pedantic -O2
CPPFLAGS := -Iinclude -MMD -MP

ifeq ($(OS),Windows_NT)
EXE := .exe
else
EXE :=
endif

BUILD   := build
OBJDIR  := $(BUILD)/obj
BINDIR  := bin
ICC     := $(BINDIR)/icc$(EXE)
OUTDIR  := $(BUILD)/integration

# Library modules (everything except the CLI entry point)
#   Phase 2: lexer, .lex I/O, LL(1) parser, .ast I/O
#   Phase 3 Stage 3A: symbol-table schema and .sym I/O
#   Phase 3 Stage 3B: semantic analyzer
#   Phase 4 Stage 4A: target-neutral IR schema and .ir / .opt1.ir I/O
#   Phase 4 Stage 4B: IR Builder (.ast + .sym -> .ir)
#   Phase 4 Stage 4C: structured-assembly schema and .asm I/O, CodeGen 1 (.ir + .sym -> .cg1.asm)
#   Phase 5: CodeGen 2 (.cg1.asm -> .cg2.asm)
#   Phase 6: Optimizer 1 (.ir -> .opt1.ir; CodeGen 1 lowers .opt1.ir, Option A)
#   Phase 7: Optimizer 2 (.cg2.asm -> .opt2.asm)
LIB_SRCS := src/lexer.cpp src/lex_writer.cpp src/lex_reader.cpp \
            src/ast_schema.cpp src/parser.cpp src/ast_writer.cpp src/ast_reader.cpp \
            src/sym_schema.cpp src/sym_writer.cpp src/sym_reader.cpp \
            src/semantic_analyzer.cpp \
            src/ir_schema.cpp src/ir_writer.cpp src/ir_reader.cpp \
            src/ir_builder.cpp \
            src/asm_schema.cpp src/asm_writer.cpp src/asm_reader.cpp src/codegen1.cpp \
            src/codegen2.cpp src/optimizer1.cpp src/optimizer2.cpp \
            src/linker.cpp
LIB_OBJS := $(LIB_SRCS:src/%.cpp=$(OBJDIR)/%.o)
MAIN_OBJ := $(OBJDIR)/main.o

UNIT_TESTS := test_lexer test_lex_writer test_lex_reader test_parser \
              test_sym_writer test_sym_reader test_semantic \
              test_ir_writer test_ir_reader test_ir_builder \
              test_asm_io test_codegen1 test_codegen2 test_optimizer1 test_optimizer2 \
              test_linker
UNIT_BINS  := $(UNIT_TESTS:%=$(BUILD)/%$(EXE))
INTEG_BIN  := $(BUILD)/test_integration$(EXE)

SAMPLES  := examples/prog1_geometry.citu examples/prog2_payroll.citu examples/prog3_grades.citu
FIXTURES := tests/fixtures/min_return.citu tests/fixtures/computeHalf.citu tests/fixtures/audit_module.citu
MULTI    := tests/fixtures/multi_lib.citu tests/fixtures/multi_app.citu
NEGDIR   := $(OUTDIR)/negative
STOPDIR  := $(OUTDIR)/stop_after
LINKDIR  := $(OUTDIR)/link dir
NATDIR   := $(OUTDIR)/native exe
PROGRAMS := $(SAMPLES) tests/fixtures/min_return.citu

.PHONY: all tests test integration check clean

# Keep test object files (otherwise make deletes them as intermediates)
.SECONDARY: $(UNIT_TESTS:%=$(OBJDIR)/%.o) $(OBJDIR)/test_integration.o

all: $(ICC)

$(ICC): $(LIB_OBJS) $(MAIN_OBJ) | $(BINDIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(OBJDIR)/%.o: src/%.cpp | $(OBJDIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(OBJDIR)/test_%.o: tests/test_%.cpp | $(OBJDIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD)/test_%$(EXE): $(OBJDIR)/test_%.o $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) $^ -o $@

tests: $(UNIT_BINS) $(INTEG_BIN)

# Unit suites read examples/ and tests/ relative to the repo root; Phase 2/3A suites
# write scratch files under bin/, test_semantic under build/test_semantic/, the
# IR I/O suites under build/test_ir/, test_ir_builder under build/test_ir_builder/,
# test_asm_io under build/test_asm_io/, test_codegen1 under build/test_codegen1/ and
# test_codegen2 under build/test_codegen2/, test_optimizer1 under build/test_optimizer1/ and
# test_optimizer2 under build/test_optimizer2/.
test: $(UNIT_BINS) | $(BINDIR)
	@status=0; for t in $(UNIT_BINS); do echo ""; echo ">>> $$t"; ./$$t || status=1; done; \
	echo ""; if [ $$status -eq 0 ]; then echo "ALL UNIT SUITES PASSED"; else echo "UNIT SUITE FAILURES"; fi; \
	exit $$status

integration: $(ICC) $(INTEG_BIN)
	@rm -rf $(OUTDIR) && mkdir -p $(OUTDIR) $(NEGDIR) $(STOPDIR)
	@echo ">>> icc: one invocation per independent program"
	@for f in $(SAMPLES) $(FIXTURES); do ./$(ICC) -d $(OUTDIR) $$f || exit 1; done
	@echo ">>> icc: one two-file program (multi_app imports multi_lib.sym)"
	./$(ICC) -d $(OUTDIR) $(MULTI)
	@echo ">>> icc --stop-after link: every program with a main (no external tools needed)"
	@for f in $(PROGRAMS); do ./$(ICC) --stop-after link -d $(OUTDIR) $$f || exit 1; done
	./$(ICC) --stop-after link -d $(OUTDIR) -o multi $(MULTI)
	./$(INTEG_BIN) $(OUTDIR)
	@echo ""; echo ">>> CLI negative checks"
	@./$(ICC) -q -d $(NEGDIR) tests/fixtures/bad_lexical.citu; s=$$?; \
	  if [ $$s -eq 1 ] && [ ! -f $(NEGDIR)/bad_lexical.lex ]; then echo "  OK: lexical error -> exit 1, no .lex"; \
	  else echo "  FAIL: bad_lexical exit=$$s"; exit 1; fi
	@./$(ICC) -q -d $(NEGDIR) tests/fixtures/bad_syntax.citu; s=$$?; \
	  if [ $$s -eq 1 ] && [ -f $(NEGDIR)/bad_syntax.lex ] && [ ! -f $(NEGDIR)/bad_syntax.ast ] && \
	  [ ! -f $(NEGDIR)/bad_syntax.sym ] && [ ! -f $(NEGDIR)/bad_syntax.ir ] && [ ! -f $(NEGDIR)/bad_syntax.cg1.asm ] && \
	  [ ! -f $(NEGDIR)/bad_syntax.cg2.asm ] && [ ! -f $(NEGDIR)/bad_syntax.opt1.ir ] && [ ! -f $(NEGDIR)/bad_syntax.opt2.asm ]; then \
	  echo "  OK: syntax error -> exit 1, .lex kept, no .ast/.sym/.ir/.opt1.ir/.cg1.asm/.cg2.asm/.opt2.asm"; \
	  else echo "  FAIL: bad_syntax exit=$$s"; exit 1; fi
	@./$(ICC) -q -d $(NEGDIR) tests/fixtures/bad_semantic.citu 2>$(NEGDIR)/sema1.err; s=$$?; \
	  if [ $$s -eq 1 ] && grep -q "SEMANTIC_ERROR_UNDECLARED_IDENTIFIER in bad_semantic.citu at Line 3" $(NEGDIR)/sema1.err && \
	  [ -f $(NEGDIR)/bad_semantic.lex ] && [ -f $(NEGDIR)/bad_semantic.ast ] && [ ! -f $(NEGDIR)/bad_semantic.sym ] && \
	  [ ! -f $(NEGDIR)/bad_semantic.sym.tmp ] && [ ! -f $(NEGDIR)/bad_semantic.ir ] && [ ! -f $(NEGDIR)/bad_semantic.ir.tmp ] && \
	  [ ! -f $(NEGDIR)/bad_semantic.cg1.asm ] && [ ! -f $(NEGDIR)/bad_semantic.cg1.asm.tmp ] && \
	  [ ! -f $(NEGDIR)/bad_semantic.cg2.asm ] && [ ! -f $(NEGDIR)/bad_semantic.cg2.asm.tmp ] && \
	  [ ! -f $(NEGDIR)/bad_semantic.opt1.ir ] && [ ! -f $(NEGDIR)/bad_semantic.opt1.ir.tmp ] && \
	  [ ! -f $(NEGDIR)/bad_semantic.opt2.asm ] && [ ! -f $(NEGDIR)/bad_semantic.opt2.asm.tmp ]; then \
	  echo "  OK: semantic error -> exit 1, diagnostic printed, .lex/.ast kept, no later stage output"; \
	  else echo "  FAIL: bad_semantic exit=$$s"; cat $(NEGDIR)/sema1.err; exit 1; fi
	@printf "PRE-EXISTING SYM\n" > $(NEGDIR)/bad_semantic.sym; printf "PRE-EXISTING IR\n" > $(NEGDIR)/bad_semantic.ir; \
	  printf "PRE-EXISTING ASM\n" > $(NEGDIR)/bad_semantic.cg1.asm; printf "PRE-EXISTING CG2\n" > $(NEGDIR)/bad_semantic.cg2.asm; \
	  printf "PRE-EXISTING OPT1\n" > $(NEGDIR)/bad_semantic.opt1.ir; printf "PRE-EXISTING OPT2\n" > $(NEGDIR)/bad_semantic.opt2.asm; \
	  ./$(ICC) -q -d $(NEGDIR) tests/fixtures/bad_semantic.citu 2>$(NEGDIR)/sema2.err; s=$$?; \
	  if [ $$s -eq 1 ] && [ "$$(cat $(NEGDIR)/bad_semantic.sym)" = "PRE-EXISTING SYM" ] && \
	  [ "$$(cat $(NEGDIR)/bad_semantic.ir)" = "PRE-EXISTING IR" ] && grep -q "bad_semantic.sym' from an earlier run" $(NEGDIR)/sema2.err && \
	  grep -q "bad_semantic.ir' from an earlier run" $(NEGDIR)/sema2.err && [ ! -f $(NEGDIR)/bad_semantic.sym.tmp ] && \
	  [ ! -f $(NEGDIR)/bad_semantic.ir.tmp ] && [ "$$(cat $(NEGDIR)/bad_semantic.cg1.asm)" = "PRE-EXISTING ASM" ] && \
	  grep -q "bad_semantic.cg1.asm' from an earlier run" $(NEGDIR)/sema2.err && \
	  [ "$$(cat $(NEGDIR)/bad_semantic.cg2.asm)" = "PRE-EXISTING CG2" ] && \
	  grep -q "bad_semantic.cg2.asm' from an earlier run" $(NEGDIR)/sema2.err && [ ! -f $(NEGDIR)/bad_semantic.cg2.asm.tmp ] && \
	  [ "$$(cat $(NEGDIR)/bad_semantic.opt1.ir)" = "PRE-EXISTING OPT1" ] && \
	  grep -q "bad_semantic.opt1.ir' from an earlier run" $(NEGDIR)/sema2.err && [ ! -f $(NEGDIR)/bad_semantic.opt1.ir.tmp ] && \
	  [ "$$(cat $(NEGDIR)/bad_semantic.opt2.asm)" = "PRE-EXISTING OPT2" ] && \
	  grep -q "bad_semantic.opt2.asm' from an earlier run" $(NEGDIR)/sema2.err && [ ! -f $(NEGDIR)/bad_semantic.opt2.asm.tmp ]; then \
	  echo "  OK: semantic error keeps every pre-existing later-stage file (.sym ... .opt2.asm) untouched and says so"; \
	  else echo "  FAIL: pre-existing .sym exit=$$s"; exit 1; fi
	@./$(ICC) -q -d $(NEGDIR) tests/fixtures/bad_semantic.citu tests/fixtures/multi_lib.citu 2>$(NEGDIR)/sema3.err; s=$$?; \
	  if [ $$s -eq 1 ] && grep -q "was not compiled" $(NEGDIR)/sema3.err && [ ! -f $(NEGDIR)/multi_lib.sym ] && \
	  [ ! -f $(NEGDIR)/multi_lib.ir ] && [ ! -f $(NEGDIR)/multi_lib.opt1.ir ] && [ ! -f $(NEGDIR)/multi_lib.cg1.asm ] && \
	  [ ! -f $(NEGDIR)/multi_lib.cg2.asm ] && [ ! -f $(NEGDIR)/multi_lib.opt2.asm ]; then \
	  echo "  OK: a failed unit stops the later units of the same program"; \
	  else echo "  FAIL: multi-file chain exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after parse -d $(STOPDIR) tests/fixtures/min_return.citu; s=$$?; \
	  if [ $$s -eq 0 ] && [ -f $(STOPDIR)/min_return.ast ] && [ ! -f $(STOPDIR)/min_return.sym ]; then \
	  echo "  OK: --stop-after parse -> .lex/.ast only (Phase 2 behaviour)"; else echo "  FAIL: stop-after parse exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after sema -d $(STOPDIR) tests/fixtures/computeHalf.citu; s=$$?; \
	  if [ $$s -eq 0 ] && [ -f $(STOPDIR)/computeHalf.sym ] && [ ! -f $(STOPDIR)/computeHalf.ir ]; then \
	  echo "  OK: --stop-after sema -> .lex/.ast/.sym, no .ir (Phase 3 behaviour)"; else echo "  FAIL: stop-after sema exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after ir -d $(STOPDIR) tests/fixtures/computeHalf.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s $(STOPDIR)/computeHalf.ir tests/golden/computeHalf.ir && [ ! -f $(STOPDIR)/computeHalf.ir.tmp ] && \
	  [ ! -f $(STOPDIR)/computeHalf.cg1.asm ] && [ ! -f $(STOPDIR)/computeHalf.opt1.ir ]; then \
	  echo "  OK: --stop-after ir -> .ir equal to the Section 5.5 golden file, no .opt1.ir/.cg1.asm"; else echo "  FAIL: stop-after ir exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after opt1 -d $(STOPDIR) tests/fixtures/audit_module.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s $(STOPDIR)/audit_module.opt1.ir tests/golden/audit_module.opt1.ir && \
	  [ ! -f $(STOPDIR)/audit_module.opt1.ir.tmp ] && [ ! -f $(STOPDIR)/audit_module.cg1.asm ]; then \
	  echo "  OK: --stop-after opt1 -> .opt1.ir equal to the Section 5.5 golden file, no .cg1.asm"; else echo "  FAIL: stop-after opt1 exit=$$s"; exit 1; fi
	@printf "OLD OPT1\n" > $(STOPDIR)/min_return.opt1.ir; \
	  ./$(ICC) -q --stop-after opt1 -d $(STOPDIR) tests/fixtures/min_return.citu; s=$$?; \
	  if [ $$s -eq 0 ] && [ "$$(head -c 25 $(STOPDIR)/min_return.opt1.ir)" = "@FORMAT | ICC_OPT1_IR | v" ]; then \
	  echo "  OK: a successful build replaces an older .opt1.ir atomically"; else echo "  FAIL: .opt1.ir replace exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after cg1 -d $(STOPDIR) tests/fixtures/computeHalf.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s $(STOPDIR)/computeHalf.cg1.asm tests/golden/computeHalf.cg1.asm && \
	  [ ! -f $(STOPDIR)/computeHalf.cg1.asm.tmp ] && [ ! -f $(STOPDIR)/computeHalf.cg2.asm ]; then \
	  echo "  OK: --stop-after cg1 -> .cg1.asm equal to the Section 5.6-F golden file, no .cg2.asm"; else echo "  FAIL: stop-after cg1 exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after cg2 -d $(STOPDIR) tests/fixtures/computeHalf.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s $(STOPDIR)/computeHalf.cg2.asm tests/golden/computeHalf.cg2.asm && \
	  [ ! -f $(STOPDIR)/computeHalf.cg2.asm.tmp ] && [ ! -f $(STOPDIR)/computeHalf.opt2.asm ]; then \
	  echo "  OK: --stop-after cg2 -> .cg2.asm equal to the Section 5.6-F golden file, no .opt2.asm"; else echo "  FAIL: stop-after cg2 exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after opt2 -d $(STOPDIR) tests/fixtures/computeHalf.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s $(STOPDIR)/computeHalf.opt2.asm tests/golden/computeHalf.opt2.asm && \
	  [ ! -f $(STOPDIR)/computeHalf.opt2.asm.tmp ]; then \
	  echo "  OK: --stop-after opt2 -> .opt2.asm equal to the Section 5.6-F golden file"; else echo "  FAIL: stop-after opt2 exit=$$s"; exit 1; fi
	@printf "OLD OPT2\n" > $(STOPDIR)/min_return.opt2.asm; \
	  ./$(ICC) -q -d $(STOPDIR) tests/fixtures/min_return.citu; s=$$?; \
	  if [ $$s -eq 0 ] && [ "$$(head -c 25 $(STOPDIR)/min_return.opt2.asm)" = "; @FORMAT | ICC_OPT2_ASM " ]; then \
	  echo "  OK: the default pipeline replaces an older .opt2.asm atomically"; else echo "  FAIL: .opt2.asm replace exit=$$s"; exit 1; fi
	@printf "OLD CG2\n" > $(STOPDIR)/audit_module.cg2.asm; \
	  ./$(ICC) -q -d $(STOPDIR) tests/fixtures/audit_module.citu; s=$$?; \
	  if [ $$s -eq 0 ] && [ "$$(head -c 24 $(STOPDIR)/audit_module.cg2.asm)" = "; @FORMAT | ICC_CG2_ASM " ]; then \
	  echo "  OK: the default pipeline replaces an older .cg2.asm atomically"; else echo "  FAIL: .cg2.asm replace exit=$$s"; exit 1; fi
	@printf "OLD ASM\n" > $(STOPDIR)/min_return.cg1.asm; \
	  ./$(ICC) -q -d $(STOPDIR) tests/fixtures/min_return.citu; s=$$?; \
	  if [ $$s -eq 0 ] && [ "$$(head -c 24 $(STOPDIR)/min_return.cg1.asm)" = "; @FORMAT | ICC_CG1_ASM " ]; then \
	  echo "  OK: the default pipeline replaces an older .cg1.asm atomically"; else echo "  FAIL: .cg1.asm replace exit=$$s"; exit 1; fi
	@printf "OLD IR\n" > $(STOPDIR)/audit_module.ir; \
	  ./$(ICC) -q -d $(STOPDIR) tests/fixtures/audit_module.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s $(STOPDIR)/audit_module.ir tests/golden/audit_module.ir; then \
	  echo "  OK: a successful build replaces an older .ir atomically"; else echo "  FAIL: .ir replace exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after codegen tests/fixtures/min_return.citu 2>/dev/null; s=$$?; \
	  if [ $$s -eq 2 ]; then echo "  OK: unknown stage -> exit 2"; else echo "  FAIL: unknown stage exit=$$s"; exit 1; fi
	@./$(ICC) -q 2>/dev/null; s=$$?; \
	  if [ $$s -eq 2 ]; then echo "  OK: no input -> exit 2"; else echo "  FAIL: no-input exit=$$s"; exit 1; fi
	@./$(ICC) -q examples/../README.md 2>/dev/null; s=$$?; \
	  if [ $$s -eq 2 ]; then echo "  OK: non-.citu input refused -> exit 2"; else echo "  FAIL: non-citu exit=$$s"; exit 1; fi
	@echo ""; echo ">>> CLI link checks (Phase 8)"
	@mkdir -p "$(LINKDIR)"; ./$(ICC) -q --stop-after link -d "$(LINKDIR)" -o "$(LINKDIR)/min app.exe" tests/fixtures/min_return.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s "$(LINKDIR)/min app.linked.asm" tests/golden/min_return.linked.asm && \
	  [ ! -f "$(LINKDIR)/min app.linked.asm.tmp" ] && [ ! -f "$(LINKDIR)/min app.obj" ] && [ ! -f "$(LINKDIR)/min app.exe" ]; then \
	  echo "  OK: --stop-after link -o 'link dir/min app.exe' -> golden .linked.asm, no .obj/.exe"; \
	  else echo "  FAIL: link to a path with spaces exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after link -d "$(LINKDIR)" -o bare tests/fixtures/min_return.citu; s=$$?; \
	  if [ $$s -eq 0 ] && cmp -s "$(LINKDIR)/bare.linked.asm" tests/golden/min_return.linked.asm; then \
	  echo "  OK: a bare -o name is placed in the -d directory"; else echo "  FAIL: bare -o exit=$$s"; exit 1; fi
	@./$(ICC) -q --stop-after link -d "$(LINKDIR)" tests/fixtures/min_return.citu examples/prog1_geometry.citu 2>"$(LINKDIR)/multi_main.err"; s=$$?; \
	  if [ $$s -eq 1 ] && grep -q "LINKER_ERROR_MULTIPLE_MAIN" "$(LINKDIR)/multi_main.err" && \
	  [ "$$(head -c 25 "$(LINKDIR)/min_return.linked.asm" 2>/dev/null)" != "; @FORMAT | ICC_LINKED_AS" ]; then \
	  echo "  OK: without -o the program is named after the first input; two mains -> LINKER_ERROR_MULTIPLE_MAIN, exit 1"; \
	  else echo "  FAIL: multiple main exit=$$s"; cat "$(LINKDIR)/multi_main.err"; exit 1; fi
	@printf "OLD LINKED\n" > "$(LINKDIR)/lib only.linked.asm"; \
	  ./$(ICC) -q --stop-after link -d "$(LINKDIR)" -o "$(LINKDIR)/lib only" tests/fixtures/computeHalf.citu 2>"$(LINKDIR)/missing.err"; s=$$?; \
	  if [ $$s -eq 1 ] && grep -q "LINKER_ERROR_MISSING_MAIN" "$(LINKDIR)/missing.err" && \
	  grep -q "lib only.linked.asm' from an earlier run" "$(LINKDIR)/missing.err" && \
	  [ "$$(cat "$(LINKDIR)/lib only.linked.asm")" = "OLD LINKED" ] && [ ! -f "$(LINKDIR)/lib only.linked.asm.tmp" ]; then \
	  echo "  OK: LINKER_ERROR_MISSING_MAIN -> exit 1, the earlier .linked.asm is kept with a note"; \
	  else echo "  FAIL: missing main exit=$$s"; cat "$(LINKDIR)/missing.err"; exit 1; fi
	@printf "OLD EXE\n" > "$(LINKDIR)/bad sema.exe"; \
	  ./$(ICC) -q -d "$(LINKDIR)" -o "$(LINKDIR)/bad sema.exe" tests/fixtures/bad_semantic.citu 2>"$(LINKDIR)/sema.err"; s=$$?; \
	  if [ $$s -eq 1 ] && grep -q "was not linked" "$(LINKDIR)/sema.err" && [ "$$(cat "$(LINKDIR)/bad sema.exe")" = "OLD EXE" ] && \
	  grep -q "bad sema.exe' from an earlier run" "$(LINKDIR)/sema.err" && [ ! -f "$(LINKDIR)/bad sema.linked.asm" ]; then \
	  echo "  OK: a compile error -> exit 1, nothing linked, the earlier .exe is kept with a note"; \
	  else echo "  FAIL: compile error with -o exit=$$s"; cat "$(LINKDIR)/sema.err"; exit 1; fi
	@./$(ICC) -q --stop-after opt2 -o x.exe tests/fixtures/min_return.citu 2>/dev/null; s=$$?; \
	  if [ $$s -eq 2 ]; then echo "  OK: -o with --stop-after opt2 -> exit 2"; else echo "  FAIL: -o/opt2 exit=$$s"; exit 1; fi
	@./$(ICC) -q tests/fixtures/min_return.citu -o 2>/dev/null; s=$$?; \
	  if [ $$s -eq 2 ]; then echo "  OK: -o without a path -> exit 2"; else echo "  FAIL: bare -o exit=$$s"; exit 1; fi
	@d="$(OUTDIR)/no tools"; mkdir -p "$$d"; cp $(ICC) "$$d/"; gxx=$$(command -v $(CXX) 2>/dev/null); \
	  if [ -n "$$gxx" ]; then for l in libstdc++-6.dll libgcc_s_dw2-1.dll libgcc_s_seh-1.dll libgcc_s_sjlj-1.dll libwinpthread-1.dll; do \
	  [ -f "$$(dirname "$$gxx")/$$l" ] && cp "$$(dirname "$$gxx")/$$l" "$$d/"; done; fi; \
	  PATH="$$PWD/$$d:/c/Windows/System32" "$$d/icc$(EXE)" -q -d "$$d" -o "$$d/app.exe" tests/fixtures/min_return.citu 2>"$$d/tool.err"; s=$$?; \
	  if [ $$s -eq 3 ] && grep -q "'nasm' was not found on PATH" "$$d/tool.err" && [ -f "$$d/app.linked.asm" ] && \
	  [ ! -f "$$d/app.obj" ] && [ ! -f "$$d/app.exe" ]; then echo "  OK: nasm missing -> exit 3 with a diagnostic, .linked.asm kept"; \
	  elif [ $$s -eq 127 ]; then echo "  SKIP: icc cannot start without its runtime DLLs on this PATH"; \
	  else echo "  FAIL: tool-missing exit=$$s"; cat "$$d/tool.err"; exit 1; fi
	@echo ""; echo ">>> Optional sanity check: nasm -f win32 on every .cg1.asm, .cg2.asm, .opt2.asm and .linked.asm"
	@if command -v nasm >/dev/null 2>&1; then status=0; \
	  for f in $(OUTDIR)/*.cg1.asm $(OUTDIR)/*.cg2.asm $(OUTDIR)/*.opt2.asm $(OUTDIR)/*.linked.asm; do out=$$(nasm -f win32 "$$f" -o "$$f.obj" 2>&1); s=$$?; \
	  if [ $$s -eq 0 ] && [ -z "$$out" ]; then echo "  OK: nasm -f win32 $$(basename $$f)"; \
	  else echo "  FAIL: nasm -f win32 $$(basename $$f) exit=$$s $$out"; status=1; fi; done; exit $$status; \
	  else echo "  SKIP: nasm not found on PATH"; fi
	@echo ""; echo ">>> Optional native check: icc -o builds PE32 executables (nasm + gcc) and their exit codes"
	@if command -v nasm >/dev/null 2>&1 && command -v gcc >/dev/null 2>&1; then status=0; mkdir -p "$(NATDIR)"; \
	  for spec in "min_return:0:tests/fixtures/min_return.citu" "prog1_geometry:100:examples/prog1_geometry.citu" \
	              "prog2_payroll:0:examples/prog2_payroll.citu" "prog3_grades:143:examples/prog3_grades.citu" \
	              "multi app:7:tests/fixtures/multi_lib.citu tests/fixtures/multi_app.citu"; do \
	  name=$${spec%%:*}; rest=$${spec#*:}; want=$${rest%%:*}; srcs=$${rest#*:}; \
	  ./$(ICC) -q -d "$(NATDIR)" -o "$(NATDIR)/$$name.exe" $$srcs; s=$$?; \
	  if [ $$s -ne 0 ] || [ ! -f "$(NATDIR)/$$name.obj" ] || [ ! -f "$(NATDIR)/$$name.exe" ] || \
	     [ -f "$(NATDIR)/$$name.tmp.obj" ] || [ -f "$(NATDIR)/$$name.tmp.exe" ]; then \
	    echo "  FAIL: icc -o '$$name.exe' exit=$$s"; status=1; continue; fi; \
	  "./$(NATDIR)/$$name.exe"; got=$$?; \
	  if [ $$got -eq $$want ]; then echo "  OK: $$name.exe exits with $$got"; \
	  else echo "  FAIL: $$name.exe exits with $$got, expected $$want"; status=1; fi; done; \
	  if objdump -f "$(NATDIR)/min_return.exe" 2>/dev/null | grep -q "pei-i386"; then echo "  OK: min_return.exe is pei-i386 (PE32)"; \
	  else echo "  FAIL: min_return.exe is not pei-i386"; status=1; fi; \
	  cp "$(NATDIR)/min_return.exe" "$(NATDIR)/keep.exe"; \
	  ./$(ICC) -q -d "$(NATDIR)" -o "$(NATDIR)/keep.exe" tests/fixtures/computeHalf.citu 2>/dev/null; s=$$?; \
	  if [ $$s -eq 1 ] && cmp -s "$(NATDIR)/keep.exe" "$(NATDIR)/min_return.exe"; then \
	  echo "  OK: LINKER_ERROR with -o keeps the earlier .exe unchanged"; else echo "  FAIL: stale .exe exit=$$s"; status=1; fi; \
	  exit $$status; \
	  else echo "  SKIP: nasm or gcc not found on PATH (native PE32 build not checked)"; fi
	@echo ""; echo "INTEGRATION PASSED"

check: test integration

$(BINDIR) $(OBJDIR):
	mkdir -p $@

clean:
	rm -rf $(BUILD) $(ICC) $(BINDIR)/*.o $(BINDIR)/test_*

-include $(LIB_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) $(UNIT_TESTS:%=$(OBJDIR)/%.d) $(OBJDIR)/test_integration.d
