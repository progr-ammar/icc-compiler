# ICC — ITU Compiler Collection

`icc` is a multi-phase compiler, written in C++17, for the **Citu (`C2`)** language.
The authoritative design document is the Phase 1 specification
[`doc/BSCS23143_Citu_Specification.md`](doc/BSCS23143_Citu_Specification.md) (v1.4).

Every compiler phase talks to the next one **only through an intermediate file on
disk** (Reader → Engine → Writer, spec §1.1). No phase hands C++ objects to another.

## Current status: Phases 2 to 7 complete

| Phase | Component | Status |
| :--- | :--- | :--- |
| 2 | Lexer → `.lex` (Lexer, LexWriter, LexReader) | Implemented and tested |
| 2 | Table-driven LL(1) parser → `.ast` (Parser, AstWriter, AstReader) | Implemented and tested |
| 3 | Symbol-table structures and `.sym` I/O (SymWriter, SymReader) | Implemented and tested |
| 3 | Two-pass semantic analyzer → `.sym`, with cross-file `.sym` imports | Implemented and tested |
| 4 | Target-neutral IR structures and `.ir`/`.opt1.ir` I/O (IrWriter, IrReader) | Implemented and tested |
| 4 | IR Builder → `.ir` (`.ast` + `.sym`) | Implemented and tested |
| 4 | Structured-assembly structures and `.asm` I/O (AsmWriter, AsmReader) | Implemented and tested |
| 4 | CodeGen 1 → `.cg1.asm` (32-bit x86 NASM, `.ir` + `.sym`) | Implemented and tested |
| 5 | CodeGen 2 → `.cg2.asm` (`.cg1.asm` only) | Implemented and tested |
| 6 | Optimizer 1 → `.opt1.ir` (target-neutral, `.ir` + `.sym`) | Implemented and tested |
| 7 | Optimizer 2 → `.opt2.asm` (x86 peephole optimizer, `.cg2.asm` only) | Implemented and tested |
| 2–7 | `icc` CLI driver (`.citu → .lex → .ast → .sym → .ir → .opt1.ir → .cg1.asm → .cg2.asm → .opt2.asm`) | Implemented and tested |
| 8 | Linker (`.linked.asm`), `.obj`, PE32 `.exe` | **Not implemented yet** |

Decision C1 is locked to **Option A**: the IR is target-neutral, Optimizer 1 works on
`.ir` → `.opt1.ir`, and CodeGen 1 lowers the optimized `.opt1.ir`.

What is implemented, per the v1.4 specification:

- **Lexer (§3.1):** 16 reserved keywords, 2 forbidden keywords (`class`, `do`), 33 terminals, and all five lexical diagnostic codes.
- **Parser (§3.2–3.3):** the 77-production grammar, driven by the 39 × 33 LL(1) table (186 populated cells, 0 conflicts). It is a stack-based table-driven parser, not recursive descent.
- **AST (§4.2):** all 23 node kinds, left-associative folding of `+ - * /`, and pre-order node IDs.
- **Semantic analysis (§3.4):**
  - **Pass 1** registers struct definitions and function headers, after importing Sections 1–2 of earlier units' `.sym` files.
  - **Pass 2** checks function bodies: scopes, function-wide unique names, strict type equality, `INT_LITERAL` adaptation, 64-bit constant folding, conditions, the `main` signature, return rules, `khali` and struct-value restrictions, and reserved names.
  - All 18 `SEMANTIC_ERROR_*` codes are produced.
  - Every AST node is annotated (§5.4).
- **IR Builder (§5.5):** three-address IR with the 23 opcodes.
  - Expressions are lowered left-to-right into temporaries; Phase 3's folded constants become `lit:` operands.
  - `agar`/`magar`/`jabtak` use labels and `JMP_FALSE`/`JMP`; calls use contiguous `PARAM` groups before `CALL`/`CALL_VOID`; returns use `RET`/`RET_VOID`.
  - Struct fields use `FIELD_LOAD`/`FIELD_STORE`.
  - The output is validated against the six IR rules and operand typing before it is written.
- **CodeGen 1 (§5.6):** one fixed 32-bit x86 NASM template per IR instruction (Option A).
  - **Frame layout:** parameters at `[ebp + 8 + 4i]` (cdecl); every local in `SYM_ID` order, then every IR temporary, gets a 4-byte slot below `ebp`; a struct takes one 4-byte slot per field.
  - **Loads and stores by type:** `mov` (dword), `movsx` (word, signed), `movzx` (word unsigned, byte).
  - **Arithmetic:** 16-bit arithmetic is followed by `cwde` or `movzx eax, ax`; division uses `cdq`/`idiv`, `cwd`/`idiv`, `xor edx, edx`/`div`, or `xor dx, dx`/`div` by type.
  - **Comparisons:** `cmp`/`setcc`, signed or unsigned by type.
  - **Calls and exports:** arguments are pushed right to left and the caller cleans up with `add esp, 4P`. Every defined function gets `global`, and every called imported function gets `extern`.
  - **Memory map:** written in the `; @MEM_STRUCT` / `@MEM_FUNC` / `@MEM_SYM` / `@MEM_TEMP` header lines.
- **Optimizer 1 (§5.5 and §3.4 rule 3):** the §5.5 transformations, repeated per function until nothing changes. It uses no register, instruction or stack offset.
  - **Constant propagation:** a forward data-flow over the function's basic blocks; labels, jumps and loop back-edges are block boundaries. A value is a constant only if it is the same constant on every path.
  - **Folding:** `ADD`/`SUB`/`MUL`/`CMP_*` are folded with the exact width and signedness of their type (wrap-around included).
  - **Algebraic identities:** `x + 0`, `x - 0`, `x * 1`, `x / 1` and `x * 0`.
  - **Branches:** `JMP_FALSE` on a constant is folded, and unreachable code is removed. A jump to the label that directly follows it, and a label no jump uses, are removed.
  - **Dead code:** a pure instruction whose temporary is never read is removed, as is an `ASSIGN`/`FIELD_STORE` to a local that is never read.
  - **Never touched:** `DIV` is never folded or deleted, so a division by zero still faults. `CALL`, `CALL_VOID` and `PARAM` are never removed or reordered.
- **CodeGen 2 (§5.6-E and its Phase 5 resolution):** reads only `.cg1.asm` and removes a temporary's stack-slot round trip when that is provably safe.
  - **`eax` consumer:** the slot is stored and then immediately reloaded into `eax`, and it is accessed nowhere else. Both records are deleted.
  - **`ecx` consumer:** the slot is stored, one plain load of the other operand into `eax` follows, and then the slot is reloaded into `ecx`. The store becomes `mov ecx, eax` and the reload is deleted.
  - **Everything else keeps its slot and its `; @MEM_TEMP` line:** call arguments, values live across other computations, calls or divisions, and multi-use or unused values.
  - The surviving slots are packed directly below the locals, and `; @MEM_FUNC` and the prologue `sub esp, N` are recomputed (`sub esp` is omitted when N is 0).
- **Optimizer 2 (§5.6-E and its Phase 7 resolutions):** reads only `.cg2.asm`. Every rewrite is guarded by a backward liveness analysis of `ecx`, `edx` and the flags over the function's records: labels, jumps and loop back-edges are followed, a `call` overwrites `eax`/`ecx`/`edx`/flags, and only `eax` is live at a `ret`. The rules:
  - `imul` by a power of two becomes `shl` (`int32`/`uint32` on `eax`, `int16`/`uint16` on `ax`, keeping `cwde`/`movzx`).
  - Unsigned `div` by a power of two becomes `shr` (`uint32`, `uint16`). Signed `idiv` is never touched, so there is never a `sar`.
  - A 32-bit store immediately followed by its reload: the reload is deleted. 16-bit and `char` reloads are always kept.
  - `mov reg, 0` becomes `xor reg, reg` where the flags are dead.
  - Conservative loop-counter promotion: one 32-bit local per function that is used inside a loop and only accessed as `dword [ebp - k]` by `mov` moves into `ebx`. `push ebx` goes right after `sub esp, N` and `pop ebx` right before every `mov esp, ebp`; the stack slot and memory map stay as they were.
  - Frames and memory-map lines are copied unchanged, including `@MEM_TEMP`.
- **File formats:** `.lex` (§5.2), `.ast` (§5.3), `.sym` (§5.4), `.ir`/`.opt1.ir` (§5.5) and the structured assembly format (§5.6-B), with full Reader validation.
  - AsmReader implements the complete §5.6-C protocol for every assembly tag (`ICC_CG1_ASM`, `ICC_CG2_ASM`, `ICC_OPT1_ASM`, `ICC_OPT2_ASM`, `ICC_LINKED_ASM`), so later phases can reuse it.

## Requirements

- `g++` with C++17 support (tested with MinGW-w64 `g++ 8.1.0`, i686).
- GNU make: `make` from Git Bash/MSYS, or `mingw32-make` with a POSIX `sh` on `PATH`.
- Optional: `nasm` on `PATH`. `make integration` then also checks that every generated `.cg1.asm`, `.cg2.asm` and `.opt2.asm` assembles with `nasm -f win32`. Nothing is linked.

## Build

```sh
make            # builds bin/icc(.exe)
make tests      # builds all test executables into build/
```

Equivalent manual build (no make):

```sh
g++ -std=c++17 -Wall -Wextra -pedantic -Iinclude \
    src/lexer.cpp src/lex_writer.cpp src/lex_reader.cpp src/ast_schema.cpp \
    src/parser.cpp src/ast_writer.cpp src/ast_reader.cpp \
    src/sym_schema.cpp src/sym_writer.cpp src/sym_reader.cpp src/semantic_analyzer.cpp \
    src/ir_schema.cpp src/ir_writer.cpp src/ir_reader.cpp src/ir_builder.cpp \
    src/asm_schema.cpp src/asm_writer.cpp src/asm_reader.cpp src/codegen1.cpp src/codegen2.cpp \
    src/optimizer1.cpp src/optimizer2.cpp \
    src/main.cpp -o bin/icc
```

The code compiles with no warnings under `-std=c++17 -Wall -Wextra -pedantic`.

## Usage

```text
icc [options] <file.citu> [<file.citu> ...]

  -d, --out-dir <dir>     write .lex/.ast/.sym/.ir/.opt1.ir/.cg1.asm/.cg2.asm/.opt2.asm into <dir> (must exist);
                          default: next to each source
  --stop-after <stage>    'lex', 'parse', 'sema', 'ir', 'opt1', 'cg1', 'cg2', or 'opt2' (default)
  -q, --quiet             print diagnostics only
  -h, --help / --version
```

Example:

```sh
mkdir -p out
./bin/icc -d out tests/fixtures/computeHalf.citu
# tests/fixtures/computeHalf.citu: 19 tokens -> out/computeHalf.lex; 14 AST nodes -> out/computeHalf.ast;
#   2 symbols -> out/computeHalf.sym; 5 IR instructions -> out/computeHalf.ir;
#   5 optimized IR instructions -> out/computeHalf.opt1.ir; 17 asm records -> out/computeHalf.cg1.asm;
#   15 asm records -> out/computeHalf.cg2.asm; 12 asm records -> out/computeHalf.opt2.asm
```

Pipeline for each input:

1. The source is read, scanned by the **Lexer**, and written by **LexWriter** to `<stem>.lex`.
2. The **Parser** is given only the path of `<stem>.lex`. It rebuilds the tokens with **LexReader**, parses them with the LL(1) table, and **AstWriter** writes `<stem>.ast`, which is then re-read with **AstReader** as a self-check.
3. The **SemanticAnalyzer** reads:
   - `<stem>.ast` through **AstReader**;
   - `<stem>.lex` through **LexReader**, used only to recover each block's closing `khtm` line for `@SCOPE_DEF` `LINE_END`;
   - the `.sym` of every earlier file on the command line through **SymReader**.

   **SymWriter** then writes `<stem>.sym`.
4. The **IrBuilder** reads `<stem>.ast` (**AstReader**) and `<stem>.sym` (**SymReader**), and **IrWriter** writes `<stem>.ir`.
5. **Optimizer1** reads `<stem>.ir` (**IrReader**, checked against the `.sym`) and `<stem>.sym` (**SymReader**), and **IrWriter** writes `<stem>.opt1.ir`.
6. **CodeGen1** reads `<stem>.opt1.ir` (**IrReader**, checked against the `.sym`) and `<stem>.sym` (**SymReader**), and **AsmWriter** writes `<stem>.cg1.asm`.
7. **CodeGen2** reads `<stem>.cg1.asm` (**AsmReader**), and **AsmWriter** writes `<stem>.cg2.asm`.
8. **Optimizer2** reads `<stem>.cg2.asm` (**AsmReader**), and **AsmWriter** writes `<stem>.opt2.asm`.

**Multi-file programs.** The files on one command line form one program, compiled in order, and each file imports the structs and functions of the files before it. Providers must therefore come before consumers:

```sh
./bin/icc -d out tests/fixtures/multi_lib.citu tests/fixtures/multi_app.citu
```

- An imported struct or function appears in the importing `.sym` with `IS_EXTERNAL = 1` and its original `SOURCE_FILE`.
- In the importing `.cg1.asm`, an imported function that is called is declared `extern`, and an imported struct has its `; @MEM_STRUCT` layout.
- An earlier file's `main` is never imported.
- Each file produces its own `.ir`, `.opt1.ir`, `.cg1.asm`, `.cg2.asm` and `.opt2.asm`. Merging modules belongs to Phase 8.
- If one file fails, the files after it are not compiled.

Independent programs need one `icc` invocation each.

**Outputs on failure.**
- Stale `<stem>.lex`/`<stem>.ast` from a previous run are removed before a file is compiled.
- `<stem>.sym`, `<stem>.ir`, `<stem>.opt1.ir`, `<stem>.cg1.asm`, `<stem>.cg2.asm` and `<stem>.opt2.asm` are written to `<name>.tmp` and renamed into place only after a successful write. A failed stage therefore never leaves a new or partial output file.
- A pre-existing `.sym`, `.ir`, `.opt1.ir`, `.cg1.asm`, `.cg2.asm` or `.opt2.asm` from an earlier run is never deleted. It is left untouched, and `icc` prints a note that it does not correspond to the current source.

Exit status: `0` success, `1` lexical/syntax/semantic/format error, `2` usage error, `3` I/O error.
Diagnostics use the specification's codes, for example:

```text
SEMANTIC_ERROR_UNDECLARED_IDENTIFIER in bad_semantic.citu at Line 3: undeclared identifier 'count'
SYNTAX_ERROR in bad_syntax.citu at Line 4, Col 5: Unexpected 'int32' (int32) while parsing T'; expected one of: ...
LEXICAL_ERROR_FORBIDDEN_CONSTRUCT in bad_lexical.citu at Line 1, Col 1: Forbidden construct 'class' is not allowed in Citu
```

`-o app.exe` (linking an executable) belongs to Phase 8 and is rejected by this build.

## Tests

```sh
make test          # all unit suites
make integration   # runs bin/icc on the samples and verifies every file it wrote
make check         # both
```

Run from the repository root. The suites read `examples/` and `tests/`. Scratch files go to these locations:
- the Phase 2 and Stage 3A suites: `bin/`;
- every later suite: its own directory under `build/` (`build/test_semantic/`, `build/test_ir/`, `build/test_ir_builder/`, `build/test_asm_io/`, `build/test_codegen1/`, `build/test_codegen2/`, `build/test_optimizer1/`, `build/test_optimizer2/`).

| Suite | Covers |
| :--- | :--- |
| `tests/test_lexer.cpp` | keywords, forbidden words, maximal munch, literals and limits, escapes, comments, coordinates, EOF position, illegal characters, sample programs |
| `tests/test_lex_writer.cpp` | `.lex` serialization, escaping, precondition rejection, I/O failure and reuse |
| `tests/test_lex_reader.cpp` | the full `.lex` validation protocol and corruption cases |
| `tests/test_parser.cpp` | LL(1) table dimensions and every cell count, golden `.ast` files from §5.3, the sample programs, precedence and associativity, all constructs, syntax errors, AstWriter/AstReader rejection cases, instance reuse, line numbers |
| `tests/test_sym_writer.cpp` | `.sym` serialization (golden `min_return.sym` from §5.4), layout and escaping, writer rejection of invalid tables, I/O failure and reuse |
| `tests/test_sym_reader.cpp` | the §5.4 SymReader validation protocol: header and counts, escapes, every invariant, round trip, reuse |
| `tests/test_semantic.cpp` | end-to-end golden `min_return.sym`, the sample programs, literal adaptation and constant folding, scopes and visibility, annotations for every node kind, cross-file imports, every `SEMANTIC_ERROR_*` code with its line, reuse, input integrity |
| `tests/test_ir_writer.cpp` | `.ir`/`.opt1.ir` serialization of the §5.5 golden files, escaping, writer rejection of invalid IR, I/O failure and reuse |
| `tests/test_ir_reader.cpp` | the §5.5 IrReader protocol: header and counts, escapes, the opcode table, Rules 1–6 with and without `.sym`/`.ast`, operand typing, reuse |
| `tests/test_ir_builder.cpp` | golden `computeHalf.ir` and `audit_module.ir` byte-for-byte, every construct (nested `agar`/`magar`, `jabtak`, structs, calls, constants), multi-file programs, all samples re-read by IrReader, failures and reuse |
| `tests/test_asm_io.cpp` | the four §5.6-F/§5.7-C assembly listings accepted and rewritten byte-for-byte, tolerated variations, header/framing/field-class errors, counts, escapes, every §5.6-C validation rule, writer validation and I/O, reuse |
| `tests/test_codegen1.cpp` | golden `computeHalf.cg1.asm` byte-for-byte, the memory map and Phase 4 layout fields, arithmetic and division for every integer type, comparisons and branches, cdecl calls and `khali` functions, multi-file `extern`, all samples re-read by AsmReader, failures and reuse |
| `tests/test_codegen2.cpp` | golden `computeHalf.cg2.asm` byte-for-byte, `eax` and `ecx` eliminations, retained and compacted temporaries (nested expressions, call arguments, values live across calls and divisions, multi-use and label-separated slots), 16-bit and unsigned arithmetic, control flow, all eight programs, `@MEM_FUNC` equal to the prologue, failures and reuse. Every `.cg2.asm` is executed next to its `.cg1.asm` by an x86 interpreter (`tests/asm_emulator.h`) and must return the same value, never access memory below `esp`, and keep the stack balanced. |
| `tests/test_optimizer1.cpp` | golden `audit_module.opt1.ir` byte-for-byte; `prog3_grades`' dead store; propagation and folding; `int16`/`uint16`/`int32`/`uint32`/`char` width, sign and overflow; division never folded (a zero divisor still faults); the identities; constant branches and unreachable code; path-dependent values and loops left alone; calls, their order and live stores preserved; all eight programs; temporary-number gaps; determinism; idempotency; failures and reuse. Each module runs through both `.ir` and `.opt1.ir` → CodeGen 1 → CodeGen 2 in the x86 interpreter, results are compared with each other and with values computed in C++, and deliberately corrupted IR is shown to be caught. |
| `tests/test_optimizer2.cpp` | three kinds of evidence, kept apart. **Golden/structural:** `computeHalf.opt2.asm` byte-for-byte, AsmReader validation, unchanged frames and memory map, determinism, idempotency, failures and reuse. **Emulator differential:** each `.cg2.asm` against its `.opt2.asm` for every rule and all eight programs; a promoted function may run at most `push`/`pop ebx` more per call and never makes more stack-memory accesses. **Independent:** values computed in C++, negative cases (live `ecx`/`edx`/flags, k = 0 or out of range, signed division, 16-bit counters) and broken optimizations the harness must catch (wrong shift count, `sar` for `idiv`, `xor` while flags are live, missing `pop ebx`). |
| `tests/test_integration.cpp` | re-reads the CLI's real `.lex`/`.ast`/`.sym`/`.ir`/`.opt1.ir`/`.cg1.asm`/`.cg2.asm`/`.opt2.asm` output, checks §2 counts and `NODE_TYPES == @TOTAL_NODES`, compares byte-for-byte with the spec golden files in `tests/golden/`, checks the two-file program, and cross-checks against independent runs |

The `integration` target also checks the CLI on failing inputs:
- lexical, syntax and semantic errors;
- that a pre-existing `.sym`, `.ir`, `.opt1.ir`, `.cg1.asm`, `.cg2.asm` and `.opt2.asm` are preserved;
- that a failure stops the later files of a multi-file program;
- every `--stop-after` stage;
- usage errors.

When `nasm` is on `PATH`, it also assembles every generated `.cg1.asm`, `.cg2.asm` and `.opt2.asm` with `nasm -f win32`.

**What the x86 interpreter (`tests/asm_emulator.h`) does and does not prove:**
- **Modelled:** `eax`/`ebx`/`ecx`/`edx`/`ebp`/`esp` and their 16- and 8-bit parts; memory operands of the form `[ebp ± k]`; the instructions CodeGen 1/2 and Optimizer 2 emit, plus `sar` (used only by mutation tests).
- **Flags** are produced only by `cmp`. Every other instruction that changes flags on real hardware invalidates them, so a program that depends on such flags fails.
- **`ebx`** must survive every call. Every run also checks for a balanced stack and for no access below `esp`.
- **Not modelled:** `esi`/`edi`, instruction encoding, alignment and timing. That part is covered by the separate `nasm -f win32` check.

**Golden files.**
- `tests/golden/` holds the complete listings of the specification.
- `computeHalf.cg2.asm` is reproduced byte-for-byte by CodeGen 2, `audit_module.opt1.ir` by Optimizer 1, and `computeHalf.opt2.asm` by Optimizer 2.
- `min_return.linked.asm` is used only as an AsmReader/AsmWriter fixture until Phase 8 exists. It still shows `mov eax, 0`, which Optimizer 2 now emits as `xor eax, eax`; the specification records that this listing will be reconciled in Phase 8.
- In `computeHalf.cg1.asm`, the three COMMENT fields that mention `%t0` are stored as `%25t0`, because §5.1 makes every COMMENT a Class A (percent-escaped) field. The §5.6-F listing in the specification is written the same way.

Expected sample results (spec §2):

| Program | Tokens (incl. `$`) | AST nodes |
| :--- | ---: | ---: |
| `examples/prog1_geometry.citu` | 122 | 84 |
| `examples/prog2_payroll.citu` | 141 | 104 |
| `examples/prog3_grades.citu` | 144 | 107 |

## Repository layout

```text
include/   headers: token.h, ast.h, lexer.h, lex_writer.h, lex_reader.h, parser.h,
           ast_schema.h, ast_writer.h, ast_reader.h, sym.h, sym_schema.h,
           sym_writer.h, sym_reader.h, semantic_analyzer.h, ir.h, ir_schema.h,
           ir_writer.h, ir_reader.h, ir_builder.h, asm.h, asm_schema.h,
           asm_writer.h, asm_reader.h, codegen1.h, codegen2.h, optimizer1.h, optimizer2.h
src/       lexer.cpp, lex_writer.cpp, lex_reader.cpp, parser.cpp,
           ast_schema.cpp (shared §4.2 node schema), ast_writer.cpp, ast_reader.cpp,
           sym_schema.cpp (shared §5.4 rules), sym_writer.cpp, sym_reader.cpp,
           semantic_analyzer.cpp, ir_schema.cpp (shared §5.5 rules), ir_writer.cpp,
           ir_reader.cpp, ir_builder.cpp, asm_schema.cpp (shared §5.6-C rules),
           asm_writer.cpp, asm_reader.cpp, codegen1.cpp, codegen2.cpp, optimizer1.cpp, optimizer2.cpp,
           main.cpp (CLI)
tests/     unit suites, test_integration.cpp, sym_test_support.h, ir_test_support.h,
           asm_test_support.h, asm_emulator.h (x86 interpreter for the CodeGen 2 tests),
           fixtures/ (inputs), golden/ (spec §5.2-§5.7 files)
examples/  the three specification sample programs
doc/       Phase 1 specification (v1.4)
bin/       build output (icc); build/ holds objects, test binaries and test scratch output
```
