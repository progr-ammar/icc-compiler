// Phase 5: CodeGen 2 test suite (Specification v1.4, Section 5.6-E and its Phase 5 resolution).
// Run from the repository root (reads examples/, tests/fixtures/ and tests/golden/,
// writes build/test_codegen2/).
//
// Every module goes through the real file-decoupled pipeline up to .cg1.asm, then
// CodeGen2 reads only that .cg1.asm and writes .cg2.asm. Besides structural checks,
// each .cg2.asm is executed next to its .cg1.asm by a small x86 interpreter
// (tests/asm_emulator.h) and must return the same value, never touch memory below
// esp, and leave the stack balanced.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define ICC_CG2_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ICC_CG2_MKDIR(path) mkdir(path, 0755)
#endif

#include "asm.h"
#include "asm_emulator.h"
#include "asm_reader.h"
#include "asm_schema.h"
#include "asm_test_support.h"
#include "asm_writer.h"
#include "ast_writer.h"
#include "codegen1.h"
#include "codegen2.h"
#include "ir_builder.h"
#include "lex_writer.h"
#include "lexer.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym_test_support.h"

using namespace symtest;
using namespace asmtest;

namespace {

const std::string kDir = "build/test_codegen2";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";

struct Built {
    bool ok = false;
    std::string stem, sym, cg1, cg2;
    AsmModule m1, m2;
    CodeGen2::Stats stats;
};

std::string readFixture(TestContext& ctx, const std::string& path) {
    std::string s;
    ctx.checkTrue(loadFileBinary(path, s), "read " + path + " (run from repo root)");
    return s;
}

// The frame invariants of every function: @MEM_FUNC == prologue `sub esp, N`
// (no `sub esp` when N = 0), every [ebp - k] inside the frame, every [ebp + k] >= +8
void checkFrames(TestContext& ctx, const AsmModule& m, const std::string& label) {
    std::string fn;
    std::map<std::string, int> sub;
    std::map<std::string, int> deepest;
    for (const AsmRecord& r : m.records) {
        if (r.recKind == "LBL" && r.field2 == "FUNC_ENTRY") {
            fn = r.field1;
        }
        if (r.recKind != "INS") {
            continue;
        }
        if (r.field1 == "sub" && r.field2 == "esp") {
            sub[fn] = std::stoi(r.field3);
        }
        for (const std::string* op : {&r.field2, &r.field3}) {
            const std::size_t b = op->find("[ebp ");
            if (b == std::string::npos) {
                continue;
            }
            const int k = std::stoi(op->substr(b + 7));
            if ((*op)[b + 5] == '-') {
                deepest[fn] = std::max(deepest[fn], k);
            } else {
                ctx.checkTrue(k >= 8, label + ": parameter operand " + *op + " is at least +8");
            }
        }
    }
    for (const MemFuncInfo& f : m.memFuncs) {
        const int prologue = sub.count(f.funcName) ? sub[f.funcName] : 0;
        ctx.checkEqual(prologue, f.stackFrameBytes, label + ": " + f.funcName + " @MEM_FUNC equals prologue sub esp");
        ctx.checkTrue(deepest[f.funcName] <= f.stackFrameBytes,
                      label + ": " + f.funcName + " never accesses below its frame");
        ctx.checkTrue(!sub.count(f.funcName) || sub[f.funcName] > 0, label + ": no 'sub esp, 0'");
    }
}

// Phases 2-4 on disk, then CodeGen 2 from the .cg1.asm alone
Built compile(TestContext& ctx, const std::string& source, const std::string& stem,
              const std::vector<std::string>& importSyms = {}) {
    Built b;
    b.stem = stem;
    const std::string base = kDir + "/" + stem;
    const std::string lex = base + ".lex", ast = base + ".ast", ir = base + ".ir";
    b.sym = base + ".sym";
    b.cg1 = base + ".cg1.asm";
    b.cg2 = base + ".cg2.asm";
    const std::string name = stem + ".citu";
    Lexer lexer(source, name);
    LexWriter lw;
    Parser parser;
    AstWriter aw;
    SemanticAnalyzer sa;
    IrBuilder ib;
    CodeGen1 cg1;
    if (!lexer.scanTokens() || !lw.write(lex, name, lexer.getTokens()) || !parser.parseFromLexFile(lex) ||
        !aw.write(ast, parser.getSourceFilename(), parser.getAstNodes()) || !sa.analyze(ast, lex, importSyms) ||
        !sa.writeSym(b.sym) || !ib.build(ast, b.sym) || !ib.writeIr(ir) || !cg1.generate(ir, b.sym) ||
        !cg1.writeAsm(b.cg1)) {
        ctx.fail(stem + ": Phase 2-4 pipeline failed: " + lexer.getErrorMessage() + parser.getErrorMessage() +
                 sa.getErrorMessage() + ib.getErrorMessage() + cg1.getErrorMessage());
        return b;
    }
    CodeGen2 cg2;
    ctx.checkTrue(cg2.generate(b.cg1), stem + ": CodeGen2::generate (" + cg2.getErrorMessage() + ")");
    ctx.checkTrue(cg2.writeAsm(b.cg2), stem + ": CodeGen2::writeAsm (" + cg2.getErrorMessage() + ")");
    ctx.checkTrue(!cg2.hasError() && cg2.getErrorCode().empty(), stem + ": no error recorded");
    asm_schema::Context c;
    c.totalAstNodes = static_cast<int>(cg1.getLayout().nodeTypes.size());
    AsmReader r1;
    AsmReader r2;
    ctx.checkTrue(r1.read(b.cg1, c), stem + ": .cg1.asm valid");
    ctx.checkTrue(r2.read(b.cg2, c), stem + ": AsmReader accepts the .cg2.asm with @TOTAL_NODES (" +
                                     r2.getErrorMessage() + ")");
    checkModulesEqual(ctx, r2.getModule(), cg2.getModule(), stem + " (disk vs memory)");
    ctx.checkEqual(r2.getModule().format, std::string("ICC_CG2_ASM"), stem + ": tag");
    ctx.checkEqual(r2.getModule().source, name, stem + ": @SOURCE");
    std::string raw;
    ctx.checkTrue(loadFileBinary(b.cg2, raw) && raw.find('\r') == std::string::npos, stem + ": LF only");
    b.m1 = r1.getModule();
    b.m2 = r2.getModule();
    b.stats = cg2.getStats();
    checkFrames(ctx, b.m1, stem + " cg1");
    checkFrames(ctx, b.m2, stem + " cg2");
    // Record accounting: 2 records per eax elimination, 1 per ecx elimination,
    // plus every `sub esp` that became `sub esp, 0`
    std::size_t subs1 = 0;
    std::size_t subs2 = 0;
    for (const AsmRecord& r : b.m1.records) subs1 += (r.field1 == "sub" && r.field2 == "esp") ? 1 : 0;
    for (const AsmRecord& r : b.m2.records) subs2 += (r.field1 == "sub" && r.field2 == "esp") ? 1 : 0;
    ctx.checkEqual(b.m2.records.size(),
                   b.m1.records.size() - 2 * static_cast<std::size_t>(b.stats.eliminatedEax) -
                       static_cast<std::size_t>(b.stats.eliminatedEcx) - (subs1 - subs2),
                   stem + ": record accounting");
    ctx.checkEqual(b.m2.memTemps.size(), static_cast<std::size_t>(b.stats.retained), stem + ": retained == @MEM_TEMP");
    ctx.checkEqual(b.m1.memTemps.size(),
                   static_cast<std::size_t>(b.stats.eliminatedEax + b.stats.eliminatedEcx + b.stats.retained),
                   stem + ": every temporary decided");
    b.ok = true;
    return b;
}

// Runs func(args) on the .cg1.asm and the .cg2.asm modules; both must succeed with
// the same eax (skipped for khali functions) and, when given, the expected value
std::vector<const AsmModule*> withDeps(const AsmModule& m, const std::vector<const AsmModule*>& deps) {
    std::vector<const AsmModule*> all = deps;
    all.push_back(&m);
    return all;
}

void checkRun(TestContext& ctx, const Built& b, const std::string& func, const std::vector<uint32_t>& args,
              bool hasExpected, uint32_t expected, bool khali = false,
              const std::vector<const AsmModule*>& deps1 = {}, const std::vector<const AsmModule*>& deps2 = {}) {
    if (!b.ok) {
        return;
    }
    std::string label = b.stem + " " + func + "(";
    for (std::size_t i = 0; i < args.size(); ++i) {
        label += (i ? "," : "") + std::to_string(static_cast<int32_t>(args[i]));
    }
    label += ")";
    asmemu::Machine e1(withDeps(b.m1, deps1));
    asmemu::Machine e2(withDeps(b.m2, deps2));
    const asmemu::Result r1 = e1.call(func, args);
    const asmemu::Result r2 = e2.call(func, args);
    ctx.checkTrue(r1.ok, label + ": .cg1.asm runs (" + r1.error + ")");
    ctx.checkTrue(r2.ok, label + ": .cg2.asm runs (" + r2.error + ")");
    if (r1.ok && r2.ok && !khali) {
        ctx.checkEqual(r2.eax, r1.eax, label + ": .cg2.asm returns what .cg1.asm returns");
        if (hasExpected) {
            ctx.checkEqual(r2.eax, expected, label + ": expected value");
        }
    }
    if (r1.ok && r2.ok) {
        ctx.checkTrue(r2.steps <= r1.steps, label + ": .cg2.asm executes no more instructions");
    }
}

std::vector<std::string> texts(const AsmModule& m) {
    std::vector<std::string> t;
    for (const AsmRecord& r : m.records) {
        t.push_back(r.nasmText);
    }
    return t;
}

void checkSequence(TestContext& ctx, const AsmModule& m, const std::vector<std::string>& seq, const std::string& label) {
    const std::vector<std::string> t = texts(m);
    for (std::size_t i = 0; i + seq.size() <= t.size(); ++i) {
        bool match = true;
        for (std::size_t k = 0; k < seq.size() && match; ++k) {
            match = t[i + k] == seq[k];
        }
        if (match) {
            return;
        }
    }
    std::string s;
    for (const std::string& x : seq) {
        s += "\n         | " + x;
    }
    ctx.fail(label + ": record sequence not found:" + s);
}

const AsmRecord* findRecord(const AsmModule& m, const std::string& text, std::size_t nth = 0) {
    for (const AsmRecord& r : m.records) {
        if (r.nasmText == text && nth-- == 0) {
            return &r;
        }
    }
    return nullptr;
}

int frameOf(const AsmModule& m, const std::string& func) {
    for (const MemFuncInfo& f : m.memFuncs) {
        if (f.funcName == func) {
            return f.stackFrameBytes;
        }
    }
    return -1;
}

std::vector<std::string> tempsOf(const AsmModule& m, const std::string& func) {
    std::vector<std::string> t;
    for (const MemTempInfo& x : m.memTemps) {
        if (x.enclosingFunc == func) {
            t.push_back(x.tempName + "@" + std::to_string(x.ebpOffset));
        }
    }
    return t;
}

uint32_t u(int32_t v) {
    return static_cast<uint32_t>(v);
}

// G1: Section 5.6-F computeHalf.cg2.asm reproduced byte-for-byte, and executed
void testG1_ComputeHalfGolden(TestContext& ctx) {
    const Built b = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(b.cg2, produced), "G1: produced readable");
    ctx.checkTrue(loadFileBinary("tests/golden/computeHalf.cg2.asm", golden), "G1: golden readable");
    ctx.checkTrue(produced == stripCR(golden), "G1: computeHalf.cg2.asm is byte-identical to the golden file");
    ctx.checkEqual(b.stats.eliminatedEax, 1, "G1: %t0 eliminated (eax consumer)");
    ctx.checkEqual(b.stats.retained, 0, "G1: no temporary retained");
    const AsmRecord* store = findRecord(b.m2, "mov dword [ebp - 4], eax");
    ctx.checkTrue(store && store->comment == "store quotient into res" && store->astNodeId == 7,
                  "G1: the surviving store keeps the ASSIGN node and gets the merged comment");
    for (uint32_t base : {0u, 1u, 7u, 100u, 4294967295u}) {
        checkRun(ctx, b, "computeHalf", {base}, true, base / 2);
    }
}

// G2: eax consumers -- ASSIGN, JMP_FALSE, RET, FIELD_STORE, the last call argument
void testG2_EaxConsumers(TestContext& ctx) {
    const char* src =
        "struct P shro\n"
        "    int32 x\n"
        "khtm\n"
        "fn int32 id ( int32 v ) shro\n"
        "    wapis v\n"
        "khtm\n"
        "fn int32 f ( int32 a , int32 b ) shro\n"
        "    int32 r\n"
        "    struct P p\n"
        "    r medalo a + b\n"
        "    p.x medalo a * b\n"
        "    agar ( r > p.x ) shro\n"
        "        r medalo id ( r - 1 )\n"
        "    khtm\n"
        "    wapis r - p.x\n"
        "khtm\n";
    const Built b = compile(ctx, src, "g2_eax");
    ctx.checkEqual(b.stats.retained, 0, "G2: every temporary has its consumer next");
    ctx.checkEqual(b.stats.eliminatedEcx, 2, "G2: the field operand of 'r > p.x' and of 'r - p.x' go through ecx");
    ctx.checkTrue(b.m2.memTemps.empty(), "G2: no @MEM_TEMP remains");
    ctx.checkEqual(frameOf(b.m2, "f"), 8, "G2: frame = r + p only");
    // ASSIGN consumer: the sum goes straight to r
    checkSequence(ctx, b.m2, {"mov eax, dword [ebp + 8]", "mov ecx, dword [ebp + 12]", "add eax, ecx",
                              "mov dword [ebp - 4], eax"}, "G2 sum into r");
    const AsmRecord* sum = findRecord(b.m2, "mov dword [ebp - 4], eax");
    ctx.checkTrue(sum && sum->comment == "store sum into r", "G2: merged comment 'store sum into r'");
    // FIELD_STORE consumer
    checkSequence(ctx, b.m2, {"imul eax, ecx", "mov dword [ebp - 8], eax"}, "G2 product into p.x");
    // JMP_FALSE consumer: the comparison flag goes straight to the test
    checkSequence(ctx, b.m2, {"setg al", "movzx eax, al", "cmp eax, 0", "je L_ENDIF_1"}, "G2 flag into branch");
    // last call argument: pushed straight from eax
    checkSequence(ctx, b.m2, {"sub eax, ecx", "push eax", "call id", "add esp, 4", "mov dword [ebp - 4], eax"},
                  "G2 argument and call result");
    // RET consumer
    checkSequence(ctx, b.m2, {"sub eax, ecx", "mov esp, ebp"}, "G2 return value in eax");
    for (int32_t a : {0, 3, -4, 100000}) {
        for (int32_t c : {0, 2, -7}) {
            const int32_t r0 = a + c;
            const int32_t px = a * c;
            const int32_t r = (r0 > px) ? r0 - 1 : r0;
            checkRun(ctx, b, "f", {u(a), u(c)}, true, u(r - px));
        }
    }
}

// G3: ecx consumers -- a right operand computed just before the consumer
void testG3_EcxConsumers(TestContext& ctx) {
    const char* src =
        "fn int32 rsub ( int32 a , int32 b , int32 c ) shro\n"
        "    wapis a - ( b - c )\n"
        "khtm\n"
        "fn int32 dv ( int32 a , int32 b ) shro\n"
        "    wapis a / ( b + 1 )\n"
        "khtm\n"
        "fn uint32 udv ( uint32 a , uint32 b ) shro\n"
        "    wapis a / ( b * 2 )\n"
        "khtm\n";
    const Built b = compile(ctx, src, "g3_ecx");
    ctx.checkEqual(b.stats.eliminatedEcx, 3, "G3: three ecx consumers");
    ctx.checkEqual(b.stats.retained, 0, "G3: nothing retained");
    checkSequence(ctx, b.m2, {"mov eax, dword [ebp + 12]", "mov ecx, dword [ebp + 16]", "sub eax, ecx", "mov ecx, eax",
                              "mov eax, dword [ebp + 8]", "sub eax, ecx", "mov esp, ebp"}, "G3 a - ( b - c )");
    const AsmRecord* keep = findRecord(b.m2, "mov ecx, eax");
    ctx.checkTrue(keep && keep->comment == "keep difference in ecx", "G3: 'keep difference in ecx' comment");
    checkSequence(ctx, b.m2, {"add eax, ecx", "mov ecx, eax", "mov eax, dword [ebp + 8]", "cdq", "idiv ecx"},
                  "G3 divisor computed into ecx before cdq/idiv");
    checkSequence(ctx, b.m2, {"imul eax, ecx", "mov ecx, eax", "mov eax, dword [ebp + 8]", "xor edx, edx", "div ecx"},
                  "G3 unsigned divisor");
    for (int32_t a : {0, 5, -9, 2147483647}) {
        for (int32_t x : {0, 4, -6}) {
            for (int32_t y : {1, -3, 77}) {
                checkRun(ctx, b, "rsub", {u(a), u(x), u(y)}, true, u(static_cast<int32_t>(
                    static_cast<uint32_t>(a) - (static_cast<uint32_t>(x) - static_cast<uint32_t>(y)))));
            }
            if (x + 1 != 0) {
                checkRun(ctx, b, "dv", {u(a), u(x)}, true, u(a / (x + 1)));
            }
        }
    }
    for (uint32_t a : {0u, 9u, 4000000000u}) {
        for (uint32_t c : {1u, 3u, 1000u}) {
            checkRun(ctx, b, "udv", {a, c}, true, a / (c * 2));
        }
    }
}

// G4: retained temporaries -- a value live across another computation keeps its
// slot; the survivors are compacted directly below the locals
void testG4_RetainedAndCompacted(TestContext& ctx) {
    const char* src =
        "fn int32 nest ( int32 a , int32 b , int32 c , int32 d ) shro\n"
        "    wapis ( a + b ) * ( c - d )\n"
        "khtm\n"
        "fn int32 pack ( int32 a , int32 b , int32 c , int32 d ) shro\n"
        "    int32 r\n"
        "    r medalo a * 2\n"
        "    r medalo r + ( a + b ) * ( c - d )\n"
        "    wapis r\n"
        "khtm\n";
    const Built b = compile(ctx, src, "g4_retain");
    // nest: %t0 = a + b is live while c - d is computed
    ctx.checkEqual(frameOf(b.m1, "nest"), 12, "G4: nest .cg1.asm frame (3 temporaries)");
    ctx.checkEqual(frameOf(b.m2, "nest"), 4, "G4: nest .cg2.asm frame (%t0 only)");
    ctx.checkTrue(tempsOf(b.m2, "nest") == std::vector<std::string>{"%t0@-4"}, "G4: nest keeps %t0 at -4");
    checkSequence(ctx, b.m2, {"push ebp", "mov ebp, esp", "sub esp, 4", "mov eax, dword [ebp + 8]",
                              "mov ecx, dword [ebp + 12]", "add eax, ecx", "mov dword [ebp - 4], eax",
                              "mov eax, dword [ebp + 16]", "mov ecx, dword [ebp + 20]", "sub eax, ecx", "mov ecx, eax",
                              "mov eax, dword [ebp - 4]", "imul eax, ecx", "mov esp, ebp"},
                  "G4 nest: %t0 kept in memory, %t1 via ecx, %t2 via eax");
    const AsmRecord* sub = findRecord(b.m2, "sub esp, 4");
    ctx.checkTrue(sub && sub->comment == "allocate %t0", "G4: nest allocation comment");
    // pack: r at -4; cg1 temps %t0..%t4 at -8..-24; only %t1 (a + b) survives: -12 -> -8
    ctx.checkEqual(frameOf(b.m1, "pack"), 24, "G4: pack .cg1.asm frame");
    ctx.checkEqual(frameOf(b.m2, "pack"), 8, "G4: pack .cg2.asm frame = r + one temporary");
    ctx.checkTrue(tempsOf(b.m1, "pack").size() == 5, "G4: pack has 5 temporaries in .cg1.asm");
    ctx.checkTrue(tempsOf(b.m2, "pack") == std::vector<std::string>{"%t1@-8"}, "G4: pack's %t1 moved from -12 to -8");
    checkSequence(ctx, b.m1, {"add eax, ecx", "mov dword [ebp - 12], eax"}, "G4 pack .cg1.asm stores %t1 at -12");
    checkSequence(ctx, b.m2, {"add eax, ecx", "mov dword [ebp - 8], eax"}, "G4 pack .cg2.asm stores %t1 at -8");
    checkSequence(ctx, b.m2, {"sub eax, ecx", "mov ecx, eax", "mov eax, dword [ebp - 8]", "imul eax, ecx"},
                  "G4 pack .cg2.asm reloads %t1 from -8");
    const AsmRecord* sub8 = findRecord(b.m2, "sub esp, 8");
    ctx.checkTrue(sub8 && sub8->comment == "allocate r and %t1", "G4: pack allocation comment");
    for (int32_t a : {1, -2, 30000}) {
        for (int32_t c : {0, 5, -11}) {
            const uint32_t ab = u(a) + u(c);
            const uint32_t cd = u(c) - u(a);
            checkRun(ctx, b, "nest", {u(a), u(c), u(c), u(a)}, true, ab * cd);
            checkRun(ctx, b, "pack", {u(a), u(c), u(c), u(a)}, true, u(a) * 2u + ab * cd);
        }
    }
}

// G5: cdecl calls -- argument temporaries and values live across a call keep their
// slots; an unused call result keeps its slot (it is never reloaded)
void testG5_Calls(TestContext& ctx) {
    const char* src =
        "fn int32 add2 ( int32 x , int32 y ) shro\n"
        "    wapis x + y\n"
        "khtm\n"
        "fn khali touch ( int16 v ) shro\n"
        "    wapis khali\n"
        "khtm\n"
        "fn int32 calls ( int32 a , int32 b ) shro\n"
        "    touch ( 0 - 1 )\n"
        "    add2 ( b , b )\n"
        "    wapis add2 ( a * 2 , add2 ( b , 3 ) ) + add2 ( a , b )\n"
        "khtm\n";
    const Built b = compile(ctx, src, "g5_calls");
    // calls: %t0 unused result; %t1 = a * 2 (live across the inner call);
    // %t2 inner result (pushed next -> eax); %t3 outer result (live across the third
    // call); %t4 third result (ecx consumer); %t5 sum (eax consumer)
    ctx.checkTrue(tempsOf(b.m2, "calls") == (std::vector<std::string>{"%t0@-4", "%t1@-8", "%t3@-12"}),
                  "G5: unused result, a * 2 and the outer result keep (compacted) slots");
    ctx.checkEqual(frameOf(b.m2, "calls"), 12, "G5: calls frame");
    checkSequence(ctx, b.m2, {"imul eax, ecx", "mov dword [ebp - 8], eax", "mov eax, 3", "push eax",
                              "mov eax, dword [ebp + 12]", "push eax", "call add2", "add esp, 8", "push eax",
                              "mov eax, dword [ebp - 8]", "push eax", "call add2", "add esp, 8",
                              "mov dword [ebp - 12], eax"}, "G5 nested call arguments");
    checkSequence(ctx, b.m2, {"call add2", "add esp, 8", "mov ecx, eax", "mov eax, dword [ebp - 12]", "add eax, ecx",
                              "mov esp, ebp"}, "G5 value live across a call stays in memory");
    checkSequence(ctx, b.m2, {"mov eax, -1", "push eax", "call touch", "add esp, 4"}, "G5 khali call");
    for (int32_t a : {0, 7, -3}) {
        for (int32_t c : {0, 2, -9}) {
            checkRun(ctx, b, "calls", {u(a), u(c)}, true, u(a * 2 + (c + 3) + (a + c)));
        }
    }
    checkRun(ctx, b, "touch", {u(5)}, false, 0, true);
}

// G6: 16-bit and unsigned arithmetic, division, comparisons, branches and loops
void testG6_TypesAndControlFlow(TestContext& ctx) {
    const char* src =
        "fn int16 dv16 ( int16 a , int16 b ) shro\n"
        "    wapis ( a * 3 ) / ( b - 2 )\n"
        "khtm\n"
        "fn uint16 du16 ( uint16 a , uint16 b ) shro\n"
        "    wapis ( a + b ) / ( b - 1 )\n"
        "khtm\n"
        "fn int32 flow ( int32 a , uint32 b , char c ) shro\n"
        "    int32 r\n"
        "    int32 i\n"
        "    r medalo 0\n"
        "    agar ( a < 0 ) shro\n"
        "        r medalo 1\n"
        "    khtm magar shro\n"
        "        r medalo 2\n"
        "    khtm\n"
        "    agar ( b >= 10 ) shro\n"
        "        r medalo r * 10\n"
        "    khtm\n"
        "    agar ( c != 'x' ) shro\n"
        "        r medalo r + 100\n"
        "    khtm\n"
        "    i medalo 0\n"
        "    jabtak ( i < 5 ) shro\n"
        "        r medalo r + i * i\n"
        "        i medalo i + 1\n"
        "    khtm\n"
        "    wapis r\n"
        "khtm\n";
    const Built b = compile(ctx, src, "g6_flow");
    checkSequence(ctx, b.m2, {"imul ax, cx", "cwde", "mov dword [ebp - 4], eax", "movsx eax, word [ebp + 12]",
                              "mov ecx, 2", "sub ax, cx", "cwde", "mov ecx, eax", "mov eax, dword [ebp - 4]", "cwd",
                              "idiv cx", "cwde", "mov esp, ebp"}, "G6 int16 division keeps a * 3 in memory");
    for (int32_t a : {0, 7, -5, 3000}) {
        for (int32_t c : {0, 1, 5, -4}) {
            const int16_t num = static_cast<int16_t>(a * 3);
            const int16_t den = static_cast<int16_t>(c - 2);
            checkRun(ctx, b, "dv16", {u(a), u(c)}, true, u(static_cast<int16_t>(num / den)));
        }
    }
    for (uint32_t a : {0u, 9u, 65535u}) {
        for (uint32_t c : {2u, 3u, 40000u}) {
            const uint16_t num = static_cast<uint16_t>(a + c);
            const uint16_t den = static_cast<uint16_t>(c - 1);
            checkRun(ctx, b, "du16", {a, c}, true, static_cast<uint32_t>(num / den));
        }
    }
    for (int32_t a : {-3, 0, 4}) {
        for (uint32_t c : {0u, 10u, 4000000000u}) {
            for (uint32_t ch : {static_cast<uint32_t>('x'), static_cast<uint32_t>('A')}) {
                int32_t r = (a < 0) ? 1 : 2;
                if (c >= 10) r *= 10;
                if (ch != 'x') r += 100;
                r += 0 + 1 + 4 + 9 + 16;
                checkRun(ctx, b, "flow", {u(a), c, ch}, true, u(r));
            }
        }
    }
}

// G7: the eight required programs -- structure, retained counts and execution
void testG7_AllPrograms(TestContext& ctx) {
    struct P { const char* path; const char* stem; int retained; };
    const std::vector<P> programs = {
        {"examples/prog1_geometry.citu", "prog1_geometry", 1},
        {"examples/prog2_payroll.citu", "prog2_payroll", 1},
        {"examples/prog3_grades.citu", "prog3_grades", 0},
        {"tests/fixtures/min_return.citu", "min_return", 0},
        {"tests/fixtures/computeHalf.citu", "computeHalf", 0},
        {"tests/fixtures/audit_module.citu", "audit_module", 0}
    };
    std::vector<Built> built;
    for (const P& p : programs) {
        built.push_back(compile(ctx, readFixture(ctx, p.path), p.stem));
        ctx.checkEqual(built.back().stats.retained, p.retained, std::string(p.stem) + ": retained temporaries");
    }
    checkRun(ctx, built[0], "main", {}, true, 100);
    checkRun(ctx, built[0], "calcArea", {5, 8}, true, 40);
    checkRun(ctx, built[0], "scaleBox", {40, 100}, true, 100);
    checkRun(ctx, built[1], "main", {}, true, 0);
    checkRun(ctx, built[1], "computeBonus", {4000, 1}, true, 2000);
    checkRun(ctx, built[1], "computeBonus", {4000, 2}, true, 1000);
    checkRun(ctx, built[2], "main", {}, true, 143);
    checkRun(ctx, built[2], "evaluateGrade", {80}, true, 'A');
    checkRun(ctx, built[2], "evaluateGrade", {50}, true, 'B');
    checkRun(ctx, built[2], "auditRecord", {100}, false, 0, true);
    checkRun(ctx, built[2], "auditRecord", {7}, false, 0, true);
    checkRun(ctx, built[3], "main", {}, true, 0);
    checkRun(ctx, built[5], "auditRecord", {42}, false, 0, true);
    // prog1: the first argument of calcArea is the retained temporary
    ctx.checkTrue(tempsOf(built[0].m2, "main").size() == 1, "G7: prog1 main keeps one argument temporary");

    // multi-file: multi_app imports multi_lib; executed as one linked program
    const Built lib = compile(ctx, readFixture(ctx, "tests/fixtures/multi_lib.citu"), "multi_lib");
    const Built app = compile(ctx, readFixture(ctx, "tests/fixtures/multi_app.citu"), "multi_app", {lib.sym});
    ctx.checkEqual(lib.stats.retained, 0, "multi_lib: retained temporaries");
    ctx.checkEqual(app.stats.retained, 1, "multi_app: retained temporaries");
    const AsmRecord* ext = findRecord(app.m2, "extern manhattan");
    ctx.checkTrue(ext != nullptr, "G7: multi_app.cg2.asm keeps extern manhattan");
    checkRun(ctx, app, "main", {}, true, 7, false, {&lib.m1}, {&lib.m2});
}

// G8: multi-use and label-separated temporaries in a hand-written .cg1.asm stay in memory
void testG8_UnsafeRoundTripsKept(TestContext& ctx) {
    AsmModule m;
    m.format = "ICC_CG1_ASM";
    m.source = "hand.citu";
    m.memFuncs.push_back(MemFuncInfo{"f", 8});
    m.memTemps.push_back(MemTempInfo{"%t0", "f", 4, -4});
    m.memTemps.push_back(MemTempInfo{"%t1", "f", 4, -8});
    auto rec = [&](const char* kind, const char* f1, const char* f2, const char* f3, const char* dt, const char* c) {
        AsmRecord r;
        r.recId = static_cast<int>(m.records.size());
        r.recKind = kind;
        r.field1 = f1;
        r.field2 = f2;
        r.field3 = f3;
        r.dataType = dt;
        r.astNodeId = (std::string(kind) == "DIR") ? -1 : 1;
        r.comment = c;
        r.nasmText = asm_schema::canonicalText(r);
        m.records.push_back(r);
    };
    rec("DIR", "SECTION", ".text", "@NONE", "@NONE", "code section");
    rec("DIR", "GLOBAL", "f", "@NONE", "@NONE", "export symbol");
    rec("LBL", "f", "FUNC_ENTRY", "f", "@NONE", "entry label");
    rec("INS", "push", "ebp", "@NONE", "@NONE", "save ebp");
    rec("INS", "mov", "ebp", "esp", "@NONE", "set frame pointer");
    rec("INS", "sub", "esp", "8", "@NONE", "allocate %t0 and %t1");
    rec("INS", "mov", "eax", "5", "int32", "load 5");
    rec("INS", "mov", "dword [ebp - 4]", "eax", "int32", "store value in %t0");
    rec("INS", "mov", "eax", "dword [ebp - 4]", "int32", "load %t0");            // adjacent, but %t0 is read twice
    rec("INS", "mov", "ecx", "dword [ebp - 4]", "int32", "load %t0 again");
    rec("INS", "add", "eax", "ecx", "int32", "compute %t0 + %t0");
    rec("INS", "mov", "dword [ebp - 8]", "eax", "int32", "store sum in %t1");
    rec("LBL", "L_JOIN", "BRANCH_TARGET", "f", "@NONE", "branch target");     // another path could reach the reload
    rec("INS", "mov", "eax", "dword [ebp - 8]", "int32", "load return value %t1");
    rec("INS", "mov", "esp", "ebp", "@NONE", "restore esp");
    rec("INS", "pop", "ebp", "@NONE", "@NONE", "restore ebp");
    rec("INS", "ret", "@NONE", "@NONE", "int32", "return to caller");
    const std::string in = kDir + "/hand.cg1.asm";
    AsmWriter w;
    ctx.checkTrue(w.write(in, m), "G8: hand-written .cg1.asm written (" + w.getErrorMessage() + ")");
    CodeGen2 cg;
    ctx.checkTrue(cg.generate(in), "G8: generate (" + cg.getErrorMessage() + ")");
    ctx.checkEqual(cg.getStats().retained, 2, "G8: the multi-use %t0 and the label-separated %t1 are retained");
    ctx.checkEqual(cg.getModule().records.size(), m.records.size(), "G8: no record removed");
    ctx.checkEqual(cg.getModule().memFuncs[0].stackFrameBytes, 8, "G8: frame unchanged");
    Built b;
    b.ok = true;
    b.stem = "hand";
    b.m1 = m;
    b.m2 = cg.getModule();
    checkFrames(ctx, b.m2, "G8");
    checkRun(ctx, b, "f", {}, true, 10);
}

// G9: input validation, failures and instance reuse
void testG9_FailuresAndReuse(TestContext& ctx) {
    const Built half = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    const Built min = compile(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    if (!half.ok || !min.ok) {
        return;
    }
    auto expectFail = [&](const std::string& path, const std::string& label) {
        CodeGen2 cg;
        ctx.checkTrue(!cg.generate(path), label + ": generate must fail");
        ctx.checkTrue(cg.hasError() && !cg.getErrorMessage().empty(), label + ": diagnostic recorded");
        const std::string code = cg.getErrorCode();
        ctx.checkTrue(cg.getModule().records.empty(), label + ": no partial module");
        ctx.checkTrue(!cg.writeAsm(kDir + "/never.cg2.asm"), label + ": writeAsm refused");
        ctx.checkTrue(!fileExists(kDir + "/never.cg2.asm"), label + ": no file written");
        return code;
    };
    ctx.checkEqual(expectFail(kDir + "/absent.cg1.asm", "G9_missing"), std::string(""), "G9: missing file is an OS error");
    ctx.checkEqual(expectFail("tests/golden/computeHalf.cg2.asm", "G9_wrong_tag"), kInv, "G9: a .cg2.asm is not CodeGen 2 input");
    std::string text;
    ctx.checkTrue(loadFileBinary(half.cg1, text), "G9: read .cg1.asm");
    const std::string bad = kDir + "/bad.cg1.asm";
    ctx.checkTrue(writeRawFileBinary(bad, mutate(ctx, text, "; @TOTAL_RECORDS | 17", "; @TOTAL_RECORDS | 18", "G9")),
                  "G9: write corrupted .cg1.asm");
    ctx.checkEqual(expectFail(bad, "G9_count"), std::string("FATAL_IO_COUNT_MISMATCH"), "G9: AsmReader error propagated");
    ctx.checkTrue(writeRawFileBinary(bad, mutate(ctx, text, "store quotient in %25t0", "store quotient in %t0", "G9")),
                  "G9: write raw-percent .cg1.asm");
    ctx.checkEqual(expectFail(bad, "G9_escape"), std::string("FATAL_IO_MALFORMED_ESCAPE"), "G9: escape error propagated");
    // A memory operand form CodeGen 2 cannot identify exactly is refused, never rewritten
    const std::string odd = mutate(ctx, mutate(ctx, text, "dword [ebp + 8]", "dword [ebp + ecx]", "G9"), "dword [ebp + 8]",
                                   "dword [ebp + ecx]", "G9");
    ctx.checkTrue(writeRawFileBinary(bad, odd), "G9: write .cg1.asm with an unsupported operand");
    ctx.checkEqual(expectFail(bad, "G9_unsupported_operand"), kInv, "G9: unsupported memory operand refused");
    std::remove(bad.c_str());

    CodeGen2 fresh;
    ctx.checkTrue(!fresh.writeAsm(kDir + "/never.cg2.asm"), "G9: writeAsm without generate refused");
    CodeGen2 cg;
    ctx.checkTrue(cg.generate(min.cg1), "G9: first generate");
    ctx.checkTrue(!cg.generate("tests/golden/computeHalf.cg2.asm"), "G9: failing generate");
    ctx.checkTrue(cg.getModule().records.empty() && cg.getStats().eliminatedEax == 0, "G9: failure clears state");
    ctx.checkTrue(cg.generate(half.cg1), "G9: recovery generate (" + cg.getErrorMessage() + ")");
    ctx.checkTrue(!cg.hasError() && cg.getErrorCode().empty() && cg.getErrorMessage().empty(), "G9: error state reset");
    ctx.checkTrue(!cg.writeAsm(kDir + "/no_such_dir/x.cg2.asm"), "G9: write into a missing directory fails");
    ctx.checkEqual(cg.getErrorCode(), std::string(""), "G9: OS write failure has empty code");
    ctx.checkTrue(cg.writeAsm(half.cg2), "G9: the module can still be written");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(half.cg2, produced) && loadFileBinary("tests/golden/computeHalf.cg2.asm", golden) &&
                  produced == stripCR(golden), "G9: reused instance reproduces computeHalf.cg2.asm byte-for-byte");
    ctx.checkTrue(cg.generate(half.cg1), "G9: regenerate");
    ctx.checkEqual(cg.getModule().records.size(), static_cast<std::size_t>(15), "G9: no accumulated records");
    ctx.checkEqual(cg.getStats().eliminatedEax, 1, "G9: statistics reset per run");
}


// G10: the interpreter used as the semantic oracle does detect broken code: a
// dropped `mov ecx, eax` changes the result, and a dropped `sub esp, N` makes the
// retained temporary live below esp
void testG10_OracleDetectsBrokenCode(TestContext& ctx) {
    const char* src =
        "fn int32 nest ( int32 a , int32 b , int32 c , int32 d ) shro\n"
        "    wapis ( a + b ) * ( c - d )\n"
        "khtm\n";
    const Built b = compile(ctx, src, "g10_oracle");
    if (!b.ok) {
        return;
    }
    AsmModule noMove = b.m2;
    AsmModule noFrame = b.m2;
    bool removedMove = false;
    bool removedSub = false;
    for (std::size_t i = 0; i < noMove.records.size(); ++i) {
        if (noMove.records[i].nasmText == "mov ecx, eax") {
            noMove.records.erase(noMove.records.begin() + static_cast<long>(i));
            removedMove = true;
            break;
        }
    }
    for (std::size_t i = 0; i < noFrame.records.size(); ++i) {
        if (noFrame.records[i].nasmText == "sub esp, 4") {
            noFrame.records.erase(noFrame.records.begin() + static_cast<long>(i));
            removedSub = true;
            break;
        }
    }
    ctx.checkTrue(removedMove && removedSub, "G10: broken variants built");
    asmemu::Machine good({&b.m2});
    asmemu::Machine badMove({&noMove});
    asmemu::Machine badFrame({&noFrame});
    const std::vector<uint32_t> args = {u(3), u(4), u(10), u(2)};
    const asmemu::Result r = good.call("nest", args);
    const asmemu::Result r1 = badMove.call("nest", args);
    const asmemu::Result r2 = badFrame.call("nest", args);
    ctx.checkTrue(r.ok && r.eax == 56u, "G10: correct .cg2.asm returns (3 + 4) * (10 - 2) = 56");
    ctx.checkTrue(r1.ok && r1.eax != r.eax, "G10: dropping 'mov ecx, eax' is detected as a wrong result");
    ctx.checkTrue(!r2.ok && r2.error == "memory access below esp", "G10: dropping 'sub esp, 4' is detected (" + r2.error + ")");
}

} // namespace

int main() {
    ICC_CG2_MKDIR("build");
    ICC_CG2_MKDIR(kDir.c_str());
    return runSuite("ICC Phase 5 CodeGen 2 Test Suite", {
        {"G1_ComputeHalf_Golden_Byte_For_Byte_And_Executed", testG1_ComputeHalfGolden},
        {"G2_Eax_Consumers_Eliminated", testG2_EaxConsumers},
        {"G3_Ecx_Consumers_Eliminated", testG3_EcxConsumers},
        {"G4_Live_Temporaries_Retained_And_Compacted", testG4_RetainedAndCompacted},
        {"G5_Cdecl_Calls_And_Call_Spanning_Values", testG5_Calls},
        {"G6_16Bit_Unsigned_Division_And_Control_Flow", testG6_TypesAndControlFlow},
        {"G7_All_Eight_Programs_Equivalent", testG7_AllPrograms},
        {"G8_Multi_Use_And_Label_Separated_Temporaries_Kept", testG8_UnsafeRoundTripsKept},
        {"G9_Failures_And_Instance_Reuse", testG9_FailuresAndReuse},
        {"G10_Semantic_Oracle_Detects_Broken_Code", testG10_OracleDetectsBrokenCode}
    });
}
