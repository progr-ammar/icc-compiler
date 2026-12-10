// Phase 7: Optimizer 2 test suite (Specification v1.4, Section 5.6-E and its Phase 7 resolutions).
// Run from the repository root (reads examples/, tests/fixtures/ and tests/golden/,
// writes build/test_optimizer2/).
//
// Three kinds of evidence are kept apart:
//   S*  golden and structural  -- byte-exact golden, AsmReader validation, determinism,
//                                 idempotency, unchanged frames and memory map, failures;
//   E*  emulator differential  -- each .cg2.asm and its .opt2.asm run side by side in
//                                 tests/asm_emulator.h (modelled subset only: see its
//                                 header; flags are produced by cmp alone, ebx must be
//                                 preserved, no access below esp, balanced stack);
//   N*  independent checks     -- C++-computed expected values, negative safety cases
//                                 on hand-written .cg2.asm, and deliberately broken
//                                 optimizations that the harness must catch.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define ICC_O2_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ICC_O2_MKDIR(path) mkdir(path, 0755)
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
#include "optimizer1.h"
#include "optimizer2.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym_reader.h"
#include "sym_test_support.h"

using namespace symtest;
using namespace asmtest;

namespace {

const std::string kDir = "build/test_optimizer2";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";

struct Built {
    bool ok = false;
    std::string stem, sym, cg2, opt2;
    AsmModule before, after;     // .cg2.asm and .opt2.asm
    Optimizer2::Stats stats;
};

std::string readFixture(TestContext& ctx, const std::string& path) {
    std::string s;
    ctx.checkTrue(loadFileBinary(path, s), "read " + path + " (run from repo root)");
    return s;
}

uint32_t u(int32_t v) {
    return static_cast<uint32_t>(v);
}

// Structural checks shared by every module (S evidence)
void checkStructure(TestContext& ctx, const Built& b) {
    ctx.checkEqual(b.after.format, std::string("ICC_OPT2_ASM"), b.stem + ": tag");
    std::size_t epilogues = 0;
    for (const AsmRecord& r : b.before.records) {
        epilogues += (r.field1 == "mov" && r.field2 == "esp" && r.field3 == "ebp") ? 1 : 0;
    }
    ctx.checkTrue(b.after.records.size() <= b.before.records.size() + b.after.memFuncs.size() + epilogues,
                  b.stem + ": records only added for push ebx / pop ebx");
    ctx.checkEqual(b.after.memFuncs.size(), b.before.memFuncs.size(), b.stem + ": @MEM_FUNC count");
    for (std::size_t i = 0; i < b.after.memFuncs.size() && i < b.before.memFuncs.size(); ++i) {
        ctx.checkEqual(b.after.memFuncs[i].stackFrameBytes, b.before.memFuncs[i].stackFrameBytes,
                       b.stem + ": frame of " + b.after.memFuncs[i].funcName + " unchanged");
    }
    ctx.checkEqual(b.after.memSyms.size(), b.before.memSyms.size(), b.stem + ": @MEM_SYM kept");
    ctx.checkEqual(b.after.memTemps.size(), b.before.memTemps.size(), b.stem + ": @MEM_TEMP copied");
    for (std::size_t i = 0; i < b.after.memTemps.size() && i < b.before.memTemps.size(); ++i) {
        ctx.checkTrue(b.after.memTemps[i].tempName == b.before.memTemps[i].tempName &&
                      b.after.memTemps[i].ebpOffset == b.before.memTemps[i].ebpOffset,
                      b.stem + ": @MEM_TEMP " + b.after.memTemps[i].tempName + " unchanged");
    }
    for (const AsmRecord& r : b.after.records) {
        ctx.checkTrue(r.field1 != "sar", b.stem + ": Optimizer 2 never emits sar");
        if (r.recKind == "INS" && !asmemu::Machine::supports(r.field1)) {
            ctx.fail(b.stem + ": emulator does not model '" + r.nasmText + "'");
        }
    }
}

Built compile(TestContext& ctx, const std::string& source, const std::string& stem,
              const std::vector<std::string>& importSyms = {}) {
    Built b;
    b.stem = stem;
    const std::string base = kDir + "/" + stem;
    const std::string lex = base + ".lex", ast = base + ".ast", ir = base + ".ir", opt1 = base + ".opt1.ir",
                      cg1 = base + ".cg1.asm";
    b.sym = base + ".sym";
    b.cg2 = base + ".cg2.asm";
    b.opt2 = base + ".opt2.asm";
    const std::string name = stem + ".citu";
    Lexer lexer(source, name);
    LexWriter lw;
    Parser parser;
    AstWriter aw;
    SemanticAnalyzer sa;
    IrBuilder ib;
    Optimizer1 o1;
    CodeGen1 c1;
    CodeGen2 c2;
    if (!lexer.scanTokens() || !lw.write(lex, name, lexer.getTokens()) || !parser.parseFromLexFile(lex) ||
        !aw.write(ast, parser.getSourceFilename(), parser.getAstNodes()) || !sa.analyze(ast, lex, importSyms) ||
        !sa.writeSym(b.sym) || !ib.build(ast, b.sym) || !ib.writeIr(ir) || !o1.optimize(ir, b.sym) ||
        !o1.writeOpt1(opt1) || !c1.generate(opt1, b.sym) || !c1.writeAsm(cg1) || !c2.generate(cg1) ||
        !c2.writeAsm(b.cg2)) {
        ctx.fail(stem + ": Phase 2-5 pipeline failed: " + lexer.getErrorMessage() + parser.getErrorMessage() +
                 sa.getErrorMessage() + ib.getErrorMessage() + o1.getErrorMessage() + c1.getErrorMessage() +
                 c2.getErrorMessage());
        return b;
    }
    Optimizer2 o2;
    ctx.checkTrue(o2.optimize(b.cg2), stem + ": Optimizer2::optimize (" + o2.getErrorMessage() + ")");
    ctx.checkTrue(o2.writeAsm(b.opt2), stem + ": Optimizer2::writeAsm (" + o2.getErrorMessage() + ")");
    ctx.checkTrue(!o2.hasError() && o2.getErrorCode().empty(), stem + ": no error recorded");
    b.stats = o2.getStats();
    SymReader sr;
    sr.read(b.sym);
    asm_schema::Context c;
    c.totalAstNodes = static_cast<int>(sr.getSymbolTable().nodeTypes.size());
    AsmReader r0;
    AsmReader r1;
    ctx.checkTrue(r0.read(b.cg2, c), stem + ": .cg2.asm valid");
    ctx.checkTrue(r1.read(b.opt2, c), stem + ": AsmReader accepts the .opt2.asm (" + r1.getErrorMessage() + ")");
    b.before = r0.getModule();
    b.after = r1.getModule();
    checkModulesEqual(ctx, b.after, o2.getModule(), stem + " (disk vs memory)");
    std::string raw;
    ctx.checkTrue(loadFileBinary(b.opt2, raw) && raw.find('\r') == std::string::npos, stem + ": LF only");
    Optimizer2 again;
    std::string raw2;
    ctx.checkTrue(again.optimize(b.cg2) && again.writeAsm(base + ".again.opt2.asm") &&
                  loadFileBinary(base + ".again.opt2.asm", raw2) && raw2 == raw, stem + ": deterministic");
    Optimizer2 twice;
    std::string raw3;
    ctx.checkTrue(twice.optimize(b.opt2) && twice.writeAsm(base + ".twice.opt2.asm") &&
                  loadFileBinary(base + ".twice.opt2.asm", raw3) && raw3 == raw,
                  stem + ": idempotent (" + twice.getErrorMessage() + ")");
    checkStructure(ctx, b);
    b.ok = true;
    return b;
}

// E evidence: both versions run, agree, the optimized one is no longer; N evidence:
// the independently computed value
void checkRun(TestContext& ctx, const Built& b, const std::string& func, const std::vector<uint32_t>& args,
              bool hasExpected, uint32_t expected, bool khali = false, const Built* lib = nullptr) {
    if (!b.ok) {
        return;
    }
    std::string label = b.stem + " " + func + "(";
    for (std::size_t i = 0; i < args.size(); ++i) {
        label += (i ? "," : "") + std::to_string(static_cast<int32_t>(args[i]));
    }
    label += ")";
    std::vector<const AsmModule*> m0 = {&b.before};
    std::vector<const AsmModule*> m1 = {&b.after};
    if (lib) {
        m0.insert(m0.begin(), &lib->before);
        m1.insert(m1.begin(), &lib->after);
    }
    asmemu::Machine e0(m0);
    asmemu::Machine e1(m1);
    const asmemu::Result r0 = e0.call(func, args);
    const asmemu::Result r1 = e1.call(func, args);
    ctx.checkTrue(r0.ok, label + ": .cg2.asm runs (" + r0.error + ")");
    ctx.checkTrue(r1.ok, label + ": .opt2.asm runs (" + r1.error + ")");
    if (r0.ok && r1.ok) {
        // Rules 1-5 only remove or replace instructions; rule 6 (approved promotion) adds
        // push ebx / pop ebx to each call of a promoted function while turning stack
        // accesses into register moves. So: at most 2 extra instructions per executed
        // call, and never more [ebp +/- k] memory accesses.
        ctx.checkTrue(r1.steps <= r0.steps + 2 * r1.calls,
                      label + ": .opt2.asm executes at most push/pop ebx more per call (" +
                      std::to_string(r1.steps) + " vs " + std::to_string(r0.steps) + ")");
        ctx.checkTrue(r1.memOps <= r0.memOps, label + ": .opt2.asm makes no more stack-memory accesses (" +
                                              std::to_string(r1.memOps) + " vs " + std::to_string(r0.memOps) + ")");
        if (!khali) {
            ctx.checkEqual(r1.eax, r0.eax, label + ": .opt2.asm returns what .cg2.asm returns");
            if (hasExpected) {
                ctx.checkEqual(r1.eax, expected, label + ": independently computed value");
            }
        }
    }
}

std::vector<std::string> functionTexts(const AsmModule& m, const std::string& func) {
    std::vector<std::string> out;
    bool in = false;
    for (const AsmRecord& r : m.records) {
        if (r.recKind == "LBL" && r.field2 == "FUNC_ENTRY") {
            in = (r.field1 == func);
        }
        if (in && r.recKind != "DIR") {
            out.push_back(r.nasmText);
        }
    }
    return out;
}

bool has(const std::vector<std::string>& t, const std::string& s) {
    for (const std::string& x : t) {
        if (x == s) return true;
    }
    return false;
}

bool hasPrefix(const std::vector<std::string>& t, const std::string& p) {
    for (const std::string& x : t) {
        if (x.compare(0, p.size(), p) == 0) return true;
    }
    return false;
}

// S1: Section 5.6-F computeHalf.opt2.asm byte-for-byte
void testS1_Golden(TestContext& ctx) {
    const Built b = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(b.opt2, produced) && loadFileBinary("tests/golden/computeHalf.opt2.asm", golden),
                  "S1: files readable");
    ctx.checkTrue(produced == stripCR(golden), "S1: computeHalf.opt2.asm is byte-identical to the golden file");
    ctx.checkEqual(b.stats.divShifts, 1, "S1: div by 2 -> shr eax, 1");
    ctx.checkEqual(b.stats.forwarded, 1, "S1: reload of res forwarded");
    for (uint32_t base : {0u, 1u, 7u, 4294967295u}) {
        checkRun(ctx, b, "computeHalf", {base}, true, base / 2);
    }
}

// E1: multiplication by 2^k -> shl (unsigned and signed, 32 and 16 bits)
void testE1_MultiplyShifts(TestContext& ctx) {
    const char* src =
        "fn uint32 mu32 ( uint32 a ) shro\n    wapis a * 8\nkhtm\n"
        "fn uint32 mutop ( uint32 a ) shro\n    wapis a * 2147483648\nkhtm\n"
        "fn int32 ms32 ( int32 a ) shro\n    wapis a * 16\nkhtm\n"
        "fn uint16 mu16 ( uint16 a ) shro\n    wapis a * 4\nkhtm\n"
        "fn int16 ms16 ( int16 a ) shro\n    wapis a * 2\nkhtm\n";
    const Built b = compile(ctx, src, "e1_mul");
    ctx.checkEqual(b.stats.mulShifts, 5, "E1: five multiplications became shifts");
    ctx.checkTrue(has(functionTexts(b.after, "mu32"), "shl eax, 3"), "E1: uint32 * 8 -> shl eax, 3");
    ctx.checkTrue(has(functionTexts(b.after, "mutop"), "shl eax, 31"), "E1: uint32 * 2^31 -> shl eax, 31");
    ctx.checkTrue(has(functionTexts(b.after, "ms32"), "shl eax, 4"), "E1: int32 * 16 -> shl eax, 4");
    const std::vector<std::string> mu16 = functionTexts(b.after, "mu16");
    ctx.checkTrue(has(mu16, "shl ax, 2") && has(mu16, "movzx eax, ax"), "E1: uint16 * 4 -> shl ax, 2 (movzx kept)");
    const std::vector<std::string> ms16 = functionTexts(b.after, "ms16");
    ctx.checkTrue(has(ms16, "shl ax, 1") && has(ms16, "cwde"), "E1: int16 * 2 -> shl ax, 1 (cwde kept)");
    for (const char* f : {"mu32", "mutop", "ms32", "mu16", "ms16"}) {
        ctx.checkTrue(!hasPrefix(functionTexts(b.after, f), "imul"), std::string("E1: no imul left in ") + f);
    }
    for (uint32_t a : {0u, 1u, 0x20000001u, 4294967295u}) {
        checkRun(ctx, b, "mu32", {a}, true, a * 8u);
        checkRun(ctx, b, "mutop", {a}, true, (a & 1u) << 31);
    }
    for (int32_t a : {0, 3, -5, 0x10000000, -2147483647}) {
        checkRun(ctx, b, "ms32", {u(a)}, true, u(a) * 16u);
    }
    for (uint32_t a : {0u, 3u, 16384u, 65535u}) {
        checkRun(ctx, b, "mu16", {a}, true, (a * 4u) & 0xFFFFu);
    }
    for (int32_t a : {-3, 100, 16384, -16385}) {
        checkRun(ctx, b, "ms16", {u(a)}, true, u(static_cast<int16_t>(a * 2)));
    }
}

// E2: unsigned division by 2^k -> shr; signed division and other divisors untouched
void testE2_DivideShifts(TestContext& ctx) {
    const char* src =
        "fn uint32 du32 ( uint32 a ) shro\n    wapis a / 16\nkhtm\n"
        "fn uint16 du16 ( uint16 a ) shro\n    wapis a / 8\nkhtm\n"
        "fn int32 ds32 ( int32 a ) shro\n    wapis a / 4\nkhtm\n"
        "fn int16 ds16 ( int16 a ) shro\n    wapis a / 2\nkhtm\n"
        "fn uint32 dn ( uint32 a ) shro\n    wapis a / 6\nkhtm\n";
    const Built b = compile(ctx, src, "e2_div");
    ctx.checkEqual(b.stats.divShifts, 2, "E2: exactly the two unsigned power-of-two divisions");
    ctx.checkTrue(has(functionTexts(b.after, "du32"), "shr eax, 4"), "E2: uint32 / 16 -> shr eax, 4");
    const std::vector<std::string> du16 = functionTexts(b.after, "du16");
    ctx.checkTrue(has(du16, "shr ax, 3") && has(du16, "movzx eax, ax"), "E2: uint16 / 8 -> shr ax, 3 (movzx kept)");
    ctx.checkTrue(has(functionTexts(b.after, "ds32"), "idiv ecx") && has(functionTexts(b.after, "ds32"), "cdq"),
                  "E2: int32 / 4 keeps cdq / idiv (never sar)");
    ctx.checkTrue(has(functionTexts(b.after, "ds16"), "idiv cx"), "E2: int16 / 2 keeps idiv cx");
    ctx.checkTrue(has(functionTexts(b.after, "dn"), "div ecx"), "E2: uint32 / 6 keeps div");
    for (uint32_t a : {0u, 15u, 16u, 4294967295u}) {
        checkRun(ctx, b, "du32", {a}, true, a / 16u);
        checkRun(ctx, b, "dn", {a}, true, a / 6u);
    }
    for (uint32_t a : {0u, 7u, 8u, 65535u}) {
        checkRun(ctx, b, "du16", {a}, true, a / 8u);
    }
    for (int32_t a : {-7, -4, -1, 0, 9, -2147483647}) {
        checkRun(ctx, b, "ds32", {u(a)}, true, u(a / 4));
    }
    for (int32_t a : {-7, -1, 5, -32768, 32767}) {
        checkRun(ctx, b, "ds16", {u(a)}, true, u(static_cast<int16_t>(a / 2)));
    }
}

// E3: 32-bit store / reload forwarding; 16-bit and char reloads are kept
void testE3_Forwarding(TestContext& ctx) {
    const char* src =
        "fn int32 fw ( int32 a ) shro\n    int32 r\n    r medalo a + 1\n    wapis r\nkhtm\n"
        "fn int16 fw16 ( int16 a ) shro\n    int16 r\n    r medalo a + 1\n    wapis r\nkhtm\n"
        "fn char fwc ( char c ) shro\n    char r\n    r medalo c\n    wapis r\nkhtm\n";
    const Built b = compile(ctx, src, "e3_fwd");
    ctx.checkEqual(b.stats.forwarded, 1, "E3: only the 32-bit reload is forwarded");
    const std::vector<std::string> fw = functionTexts(b.after, "fw");
    ctx.checkTrue(has(fw, "mov dword [ebp - 4], eax") && !has(fw, "mov eax, dword [ebp - 4]"),
                  "E3: int32 store kept, reload deleted");
    bool comment = false;
    for (const AsmRecord& r : b.after.records) {
        comment = comment || r.comment == "store sum into r" ||
                  r.comment == "store into r; eax already holds the return value";
    }
    ctx.checkTrue(comment, "E3: forwarded store says eax already holds the return value");
    ctx.checkTrue(has(functionTexts(b.after, "fw16"), "movsx eax, word [ebp - 4]"), "E3: 16-bit reload kept");
    ctx.checkTrue(has(functionTexts(b.after, "fwc"), "movzx eax, byte [ebp - 4]"), "E3: char reload kept");
    for (int32_t a : {0, 41, -1, 2147483646}) {
        checkRun(ctx, b, "fw", {u(a)}, true, u(a) + 1u);
    }
    for (int32_t a : {0, 32767, -2}) {
        checkRun(ctx, b, "fw16", {u(a)}, true, u(static_cast<int16_t>(a + 1)));
    }
    checkRun(ctx, b, "fwc", {static_cast<uint32_t>('Q')}, true, static_cast<uint32_t>('Q'));
}

// E4: mov reg, 0 -> xor reg, reg (EFLAGS dead)
void testE4_XorZero(TestContext& ctx) {
    const char* src =
        "fn int32 z ( ) shro\n    wapis 0\nkhtm\n"
        "fn int32 c0 ( int32 a ) shro\n    int32 r\n    r medalo 1\n"
        "    agar ( a > 0 ) shro\n        r medalo 2\n    khtm\n    wapis r\nkhtm\n";
    const Built b = compile(ctx, src, "e4_xor");
    ctx.checkTrue(has(functionTexts(b.after, "z"), "xor eax, eax"), "E4: return 0 -> xor eax, eax");
    ctx.checkTrue(has(functionTexts(b.after, "c0"), "xor ecx, ecx"), "E4: compare operand 0 -> xor ecx, ecx");
    ctx.checkTrue(b.stats.xorZeroed >= 2, "E4: statistics");
    checkRun(ctx, b, "z", {}, true, 0);
    for (int32_t a : {-1, 0, 5}) {
        checkRun(ctx, b, "c0", {u(a)}, true, a > 0 ? 2u : 1u);
    }
}

// E5: conservative 32-bit loop-counter promotion to ebx
void testE5_Promotion(TestContext& ctx) {
    const char* src =
        "fn int32 sum ( int32 n ) shro\n    int32 i\n    int32 s\n    i medalo 0\n    s medalo 0\n"
        "    jabtak ( i < n ) shro\n        s medalo s + i\n        i medalo i + 1\n    khtm\n    wapis s\nkhtm\n"
        "fn int32 nest ( int32 n ) shro\n    int32 k\n    int32 t\n    k medalo 0\n    t medalo 0\n"
        "    jabtak ( k < n ) shro\n        t medalo t + sum ( k )\n        k medalo k + 1\n    khtm\n    wapis t\nkhtm\n"
        "fn int16 small ( int16 n ) shro\n    int16 j\n    j medalo 0\n"
        "    jabtak ( j < n ) shro\n        j medalo j + 1\n    khtm\n    wapis j\nkhtm\n";
    const Built b = compile(ctx, src, "e5_promo");
    ctx.checkEqual(b.stats.promoted, 2, "E5: sum and nest each promote one 32-bit local; the int16 one does not");
    const std::vector<std::string> sum = functionTexts(b.after, "sum");
    ctx.checkTrue(has(sum, "push ebx") && has(sum, "pop ebx"), "E5: sum saves and restores ebx");
    std::size_t sub = 0, push = 0, pop = 0, restore = 0;
    for (std::size_t i = 0; i < sum.size(); ++i) {
        if (sum[i] == "sub esp, 8") sub = i;
        if (sum[i] == "push ebx") push = i;
        if (sum[i] == "pop ebx") pop = i;
        if (sum[i] == "mov esp, ebp") restore = i;
    }
    ctx.checkTrue(push == sub + 1 && pop + 1 == restore, "E5: push ebx right after sub esp, pop ebx right before mov esp, ebp");
    const std::vector<std::string> small = functionTexts(b.after, "small");
    ctx.checkTrue(!has(small, "push ebx"), "E5: the 16-bit loop counter stays in memory");
    for (const AsmRecord& r : b.after.records) {
        ctx.checkTrue(!(r.field1 == "mov" && r.field2 == "ebx" && r.field3 == "ebx"), "E5: no mov ebx, ebx");
    }
    ctx.checkTrue(b.after.memSyms.size() == b.before.memSyms.size(), "E5: @MEM_SYM unchanged");
    for (int32_t n : {0, 1, 5, 40}) {
        checkRun(ctx, b, "sum", {u(n)}, true, u(n * (n - 1) / 2));
        int32_t t = 0;
        for (int32_t k = 0; k < n; ++k) t += k * (k - 1) / 2;
        checkRun(ctx, b, "nest", {u(n)}, true, u(t));   // ebx-promoted caller calls an ebx-promoted callee
        checkRun(ctx, b, "small", {u(n)}, true, u(n));
    }
    // A module that declares a 4-byte struct promotes nothing (a 4-byte @MEM_SYM could be it)
    const char* withStruct =
        "struct One shro\n    int32 v\nkhtm\n"
        "fn int32 g ( int32 n ) shro\n    struct One o\n    int32 i\n    i medalo 0\n    o.v medalo 0\n"
        "    jabtak ( i < n ) shro\n        i medalo i + 1\n    khtm\n    wapis i + o.v\nkhtm\n";
    const Built s = compile(ctx, withStruct, "e5_struct");
    ctx.checkEqual(s.stats.promoted, 0, "E5: no promotion when a 4-byte struct exists");
    checkRun(ctx, s, "g", {u(6)}, true, 6);
}

// E6 + N: all eight programs, differential and independently computed values
void testE6_AllPrograms(TestContext& ctx) {
    const Built p1 = compile(ctx, readFixture(ctx, "examples/prog1_geometry.citu"), "prog1_geometry");
    const Built p2 = compile(ctx, readFixture(ctx, "examples/prog2_payroll.citu"), "prog2_payroll");
    const Built p3 = compile(ctx, readFixture(ctx, "examples/prog3_grades.citu"), "prog3_grades");
    const Built mr = compile(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    const Built ch = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    const Built am = compile(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    const Built lib = compile(ctx, readFixture(ctx, "tests/fixtures/multi_lib.citu"), "multi_lib");
    const Built app = compile(ctx, readFixture(ctx, "tests/fixtures/multi_app.citu"), "multi_app", {lib.sym});
    checkRun(ctx, p1, "main", {}, true, 100);
    checkRun(ctx, p1, "calcArea", {5, 8}, true, 40);
    checkRun(ctx, p1, "scaleBox", {40, 100}, true, 100);
    checkRun(ctx, p1, "scaleBox", {u(-35), 100}, true, 105);
    checkRun(ctx, p2, "main", {}, true, 0);
    checkRun(ctx, p2, "computeBonus", {4000, 1}, true, 2000);
    checkRun(ctx, p2, "computeBonus", {4001, 2}, true, 1000);
    checkRun(ctx, p3, "main", {}, true, 143);
    checkRun(ctx, p3, "evaluateGrade", {80}, true, 'A');
    checkRun(ctx, mr, "main", {}, true, 0);
    checkRun(ctx, ch, "computeHalf", {9}, true, 4);
    checkRun(ctx, am, "auditRecord", {3}, false, 0, true);
    checkRun(ctx, app, "main", {}, true, 7, false, &lib);
    // prog1's scaleBox and prog3's boosted are promoted; prog2's 16-bit months is not
    ctx.checkTrue(has(functionTexts(p1.after, "scaleBox"), "push ebx"), "E6: prog1 scaleBox promotes result");
    ctx.checkTrue(has(functionTexts(p3.after, "main"), "push ebx"), "E6: prog3 main promotes boosted");
    bool monthsInMemory = false;
    for (const std::string& t : functionTexts(p2.after, "main")) {
        monthsInMemory = monthsInMemory || t == "movsx eax, word [ebp - 20]";
    }
    ctx.checkTrue(monthsInMemory, "E6: prog2's int16 months stays in memory");
    ctx.checkEqual(p1.after.memTemps.size(), static_cast<std::size_t>(1), "E6: prog1 keeps its @MEM_TEMP");
    ctx.checkEqual(p2.after.memTemps.size(), static_cast<std::size_t>(1), "E6: prog2 keeps its @MEM_TEMP");
    ctx.checkEqual(app.after.memTemps.size(), static_cast<std::size_t>(1), "E6: multi_app keeps its @MEM_TEMP");
}

// A one-function .cg2.asm with frame 0 around `body`, written to disk
AsmModule handModule(const std::vector<std::vector<std::string>>& body) {
    AsmModule m;
    m.format = "ICC_CG2_ASM";
    m.source = "hand.citu";
    m.memFuncs.push_back(MemFuncInfo{"f", 0});
    auto rec = [&](const std::string& kind, const std::string& f1, const std::string& f2, const std::string& f3,
                   const std::string& dt) {
        AsmRecord r;
        r.recId = static_cast<int>(m.records.size());
        r.recKind = kind;
        r.field1 = f1;
        r.field2 = f2;
        r.field3 = f3;
        r.dataType = dt;
        r.astNodeId = kind == "DIR" ? -1 : 1;
        r.comment = "hand";
        r.nasmText = asm_schema::canonicalText(r);
        m.records.push_back(r);
    };
    rec("DIR", "SECTION", ".text", "@NONE", "@NONE");
    rec("DIR", "GLOBAL", "f", "@NONE", "@NONE");
    rec("LBL", "f", "FUNC_ENTRY", "f", "@NONE");
    rec("INS", "push", "ebp", "@NONE", "@NONE");
    rec("INS", "mov", "ebp", "esp", "@NONE");
    for (const std::vector<std::string>& b : body) {
        rec("INS", b[0], b[1], b[2], b[3]);
    }
    rec("INS", "mov", "esp", "ebp", "@NONE");
    rec("INS", "pop", "ebp", "@NONE", "@NONE");
    rec("INS", "ret", "@NONE", "@NONE", "int32");
    return m;
}

// Optimizes a hand-written .cg2.asm; returns the optimized module
AsmModule optimizeHand(TestContext& ctx, const AsmModule& m, const std::string& stem) {
    const std::string path = kDir + "/" + stem + ".cg2.asm";
    AsmWriter w;
    ctx.checkTrue(w.write(path, m), stem + ": written (" + w.getErrorMessage() + ")");
    Optimizer2 o;
    ctx.checkTrue(o.optimize(path), stem + ": optimize (" + o.getErrorMessage() + ")");
    return o.getModule();
}

std::vector<std::string> texts(const AsmModule& m) {
    std::vector<std::string> t;
    for (const AsmRecord& r : m.records) t.push_back(r.nasmText);
    return t;
}

// N1: rewrites that liveness or the rule bounds must block
void testN1_NegativeSafety(TestContext& ctx) {
    struct Case {
        const char* name;
        std::vector<std::vector<std::string>> body;
        const char* mustKeep;
        uint32_t expected;
    };
    const std::vector<Case> cases = {
        {"live_ecx_after_imul", {{"mov", "eax", "3", "int32"}, {"mov", "ecx", "8", "int32"}, {"imul", "eax", "ecx", "int32"},
                                 {"add", "eax", "ecx", "int32"}}, "imul eax, ecx", 32},
        {"live_edx_after_div", {{"mov", "eax", "13", "uint32"}, {"mov", "ecx", "4", "uint32"}, {"xor", "edx", "edx", "uint32"},
                                {"div", "ecx", "@NONE", "uint32"}, {"add", "eax", "edx", "uint32"}}, "div ecx", 4},
        {"live_flags_at_mov_zero", {{"mov", "eax", "5", "int32"}, {"mov", "ecx", "5", "int32"}, {"cmp", "eax", "ecx", "int32"},
                                    {"mov", "ecx", "0", "int32"}, {"sete", "al", "@NONE", "int32"},
                                    {"movzx", "eax", "al", "int32"}}, "mov ecx, 0", 1},
        {"multiplier_one_k0", {{"mov", "eax", "7", "int32"}, {"mov", "ecx", "1", "int32"}, {"imul", "eax", "ecx", "int32"}},
         "imul eax, ecx", 7},
        {"divisor_one_k0", {{"mov", "eax", "7", "uint32"}, {"mov", "ecx", "1", "uint32"}, {"xor", "edx", "edx", "uint32"},
                            {"div", "ecx", "@NONE", "uint32"}}, "div ecx", 7},
        {"sixteen_bit_k16", {{"mov", "eax", "3", "int16"}, {"mov", "ecx", "65536", "int16"}, {"imul", "ax", "cx", "int16"},
                             {"cwde", "@NONE", "@NONE", "int16"}}, "imul ax, cx", 0},
        {"negative_multiplier", {{"mov", "eax", "3", "int32"}, {"mov", "ecx", "-8", "int32"}, {"imul", "eax", "ecx", "int32"}},
         "imul eax, ecx", u(-24)},
        {"signed_div_by_two", {{"mov", "eax", "-7", "int32"}, {"mov", "ecx", "2", "int32"}, {"cdq", "@NONE", "@NONE", "int32"},
                               {"idiv", "ecx", "@NONE", "int32"}}, "idiv ecx", u(-3)}
    };
    for (const Case& c : cases) {
        const AsmModule before = handModule(c.body);
        const AsmModule after = optimizeHand(ctx, before, std::string("n1_") + c.name);
        const std::vector<std::string> t = texts(after);
        ctx.checkTrue(has(t, c.mustKeep), std::string("N1 ") + c.name + ": '" + c.mustKeep + "' is kept");
        ctx.checkTrue(!hasPrefix(t, "shl") && !hasPrefix(t, "shr") && !hasPrefix(t, "sar"),
                      std::string("N1 ") + c.name + ": no shift introduced");
        asmemu::Machine e0({&before});
        asmemu::Machine e1({&after});
        const asmemu::Result r0 = e0.call("f", {});
        const asmemu::Result r1 = e1.call("f", {});
        ctx.checkTrue(r0.ok && r1.ok && r0.eax == r1.eax && r1.eax == c.expected,
                      std::string("N1 ") + c.name + ": same and expected result (" + r0.error + r1.error + ")");
    }
}

// N2: deliberately broken optimizations are caught by the harness
void testN2_Mutations(TestContext& ctx) {
    const char* src =
        "fn uint32 mu32 ( uint32 a ) shro\n    wapis a * 8\nkhtm\n"
        "fn int32 ds32 ( int32 a ) shro\n    wapis a / 4\nkhtm\n"
        "fn int32 sum ( int32 n ) shro\n    int32 i\n    int32 s\n    i medalo 0\n    s medalo 0\n"
        "    jabtak ( i < n ) shro\n        s medalo s + i\n        i medalo i + 1\n    khtm\n    wapis s\nkhtm\n";
    const Built b = compile(ctx, src, "n2_mut");
    if (!b.ok) {
        return;
    }
    asmemu::Machine good({&b.before});
    // 1. wrong shift count
    AsmModule wrongShift = b.after;
    bool m1 = false;
    for (AsmRecord& r : wrongShift.records) {
        if (r.field1 == "shl" && r.field3 == "3") {
            r.field3 = "2";
            m1 = true;
        }
    }
    asmemu::Machine e1({&wrongShift});
    ctx.checkTrue(m1 && e1.call("mu32", {5}).eax != good.call("mu32", {5}).eax, "N2: wrong shift count is caught");
    // 2. sar replacing a signed idiv (rounds toward -infinity)
    AsmModule sar = b.before;
    std::vector<AsmRecord> recs;
    bool m2 = false;
    for (std::size_t i = 0; i < sar.records.size(); ++i) {
        const AsmRecord& r = sar.records[i];
        if (r.field1 == "mov" && r.field2 == "ecx" && r.field3 == "4" && i + 2 < sar.records.size() &&
            sar.records[i + 1].field1 == "cdq" && sar.records[i + 2].field1 == "idiv") {
            AsmRecord s = sar.records[i + 2];
            s.field1 = "sar";
            s.field2 = "eax";
            s.field3 = "2";
            recs.push_back(s);
            i += 2;
            m2 = true;
            continue;
        }
        recs.push_back(r);
    }
    sar.records = recs;
    asmemu::Machine e2({&sar});
    ctx.checkTrue(m2 && e2.call("ds32", {u(-7)}).eax != good.call("ds32", {u(-7)}).eax,
                  "N2: sar for a signed division by 4 is caught (-7 / 4)");
    // 3. xor inserted while EFLAGS are live
    const AsmModule live = handModule({{"mov", "eax", "5", "int32"}, {"mov", "ecx", "5", "int32"},
                                       {"cmp", "eax", "ecx", "int32"}, {"xor", "ecx", "ecx", "int32"},
                                       {"sete", "al", "@NONE", "int32"}, {"movzx", "eax", "al", "int32"}});
    asmemu::Machine e3({&live});
    const asmemu::Result r3 = e3.call("f", {});
    ctx.checkTrue(!r3.ok && r3.error.find("EFLAGS") != std::string::npos,
                  "N2: xor while EFLAGS are live is caught (" + r3.error + ")");
    // 4. ebx not restored
    AsmModule noPop = b.after;
    std::vector<AsmRecord> kept;
    bool m4 = false;
    for (const AsmRecord& r : noPop.records) {
        if (r.field1 == "pop" && r.field2 == "ebx") {
            m4 = true;
            continue;
        }
        kept.push_back(r);
    }
    noPop.records = kept;
    asmemu::Machine e4({&noPop});
    const asmemu::Result r4 = e4.call("sum", {u(5)});
    ctx.checkTrue(m4 && !r4.ok && r4.error.find("ebx") != std::string::npos,
                  "N2: a missing pop ebx is caught (" + r4.error + ")");
}

// S2: failures and instance reuse
void testS2_FailuresAndReuse(TestContext& ctx) {
    const Built ch = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    if (!ch.ok) {
        return;
    }
    auto expectFail = [&](const std::string& path, const std::string& label) {
        Optimizer2 o;
        ctx.checkTrue(!o.optimize(path), label + ": optimize must fail");
        ctx.checkTrue(o.hasError() && !o.getErrorMessage().empty(), label + ": diagnostic recorded");
        const std::string code = o.getErrorCode();
        ctx.checkTrue(o.getModule().records.empty(), label + ": no partial module");
        ctx.checkTrue(!o.writeAsm(kDir + "/never.opt2.asm"), label + ": writeAsm refused");
        ctx.checkTrue(!fileExists(kDir + "/never.opt2.asm"), label + ": no file written");
        return code;
    };
    ctx.checkEqual(expectFail(kDir + "/absent.cg2.asm", "S2_missing"), std::string(""), "S2: OS error");
    ctx.checkEqual(expectFail("tests/golden/computeHalf.cg1.asm", "S2_cg1_input"), kInv, "S2: .cg1.asm is not its input");
    std::string text;
    ctx.checkTrue(loadFileBinary(ch.cg2, text), "S2: read .cg2.asm");
    const std::string bad = kDir + "/bad.cg2.asm";
    ctx.checkTrue(writeRawFileBinary(bad, mutate(ctx, text, "; @TOTAL_RECORDS | 15", "; @TOTAL_RECORDS | 16", "S2")),
                  "S2: write malformed");
    ctx.checkEqual(expectFail(bad, "S2_count"), std::string("FATAL_IO_COUNT_MISMATCH"), "S2: AsmReader error propagated");
    std::remove(bad.c_str());
    Optimizer2 fresh;
    ctx.checkTrue(!fresh.writeAsm(kDir + "/never.opt2.asm"), "S2: writeAsm without optimize refused");
    Optimizer2 o;
    ctx.checkTrue(o.optimize(ch.cg2), "S2: first run");
    ctx.checkTrue(!o.optimize("tests/golden/computeHalf.cg1.asm"), "S2: failing run");
    ctx.checkTrue(o.getModule().records.empty() && o.getStats().divShifts == 0, "S2: failure clears state");
    ctx.checkTrue(o.optimize("tests/golden/computeHalf.cg2.asm"), "S2: recovery on the golden .cg2.asm");
    ctx.checkTrue(!o.hasError() && o.getErrorCode().empty(), "S2: error state reset");
    ctx.checkTrue(!o.writeAsm(kDir + "/no_such_dir/x.opt2.asm"), "S2: missing directory fails");
    ctx.checkEqual(o.getErrorCode(), std::string(""), "S2: OS write failure has empty code");
    ctx.checkTrue(o.writeAsm(kDir + "/reuse.opt2.asm"), "S2: write after recovery");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(kDir + "/reuse.opt2.asm", produced) &&
                  loadFileBinary("tests/golden/computeHalf.opt2.asm", golden) && produced == stripCR(golden),
                  "S2: the golden .cg2.asm itself optimizes to the golden .opt2.asm");
}

} // namespace

int main() {
    ICC_O2_MKDIR("build");
    ICC_O2_MKDIR(kDir.c_str());
    return runSuite("ICC Phase 7 Optimizer 2 Test Suite", {
        {"S1_ComputeHalf_Golden_Byte_For_Byte", testS1_Golden},
        {"E1_Multiply_By_Power_Of_Two_To_Shl", testE1_MultiplyShifts},
        {"E2_Unsigned_Divide_To_Shr_Signed_Untouched", testE2_DivideShifts},
        {"E3_32Bit_Forwarding_Only", testE3_Forwarding},
        {"E4_Mov_Zero_To_Xor_With_Dead_Flags", testE4_XorZero},
        {"E5_Conservative_Loop_Counter_Promotion", testE5_Promotion},
        {"E6_All_Eight_Programs", testE6_AllPrograms},
        {"N1_Negative_Safety_Cases", testN1_NegativeSafety},
        {"N2_Broken_Optimizations_Are_Caught", testN2_Mutations},
        {"S2_Failures_And_Instance_Reuse", testS2_FailuresAndReuse}
    });
}
