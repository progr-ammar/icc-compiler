// Phase 6: Optimizer 1 test suite (Specification v1.4, Sections 3.4 rule 3 and 5.5; Option A).
// Run from the repository root (reads examples/, tests/fixtures/ and tests/golden/,
// writes build/test_optimizer1/).
//
// Every module goes through the real file-decoupled pipeline:
//   source -> .lex -> .ast -> .sym -> .ir -> Optimizer1 -> .opt1.ir
// and both the unoptimized (.ir) and the optimized (.opt1.ir) IR are then lowered
// through CodeGen 1 and CodeGen 2 and executed by the x86 interpreter of
// tests/asm_emulator.h. Results are compared with each other and with values
// computed independently in C++.

#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define ICC_O1_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ICC_O1_MKDIR(path) mkdir(path, 0755)
#endif

#include "asm.h"
#include "asm_emulator.h"
#include "asm_reader.h"
#include "ast_writer.h"
#include "codegen1.h"
#include "codegen2.h"
#include "ir.h"
#include "ir_builder.h"
#include "ir_reader.h"
#include "ir_schema.h"
#include "ir_writer.h"
#include "lex_writer.h"
#include "lexer.h"
#include "optimizer1.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym_reader.h"
#include "sym_test_support.h"

using namespace symtest;

namespace {

const std::string kDir = "build/test_optimizer1";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";

std::string stripCR(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c != '\r') {
            out.push_back(c);
        }
    }
    return out;
}

std::string readFixture(TestContext& ctx, const std::string& path) {
    std::string s;
    ctx.checkTrue(loadFileBinary(path, s), "read " + path + " (run from repo root)");
    return s;
}

std::string brief(const IRInstruction& i) {
    return i.opcode + " " + i.dataType + " " + i.dest + " " + i.arg1 + " " + i.arg2;
}

struct Built {
    bool ok = false;
    std::string stem, sym, ir, opt1;
    std::vector<IRInstruction> before, after;
    Optimizer1::Stats stats;
    AsmModule unopt, opt;       // .cg2.asm of each pipeline
    AsmModule unoptCg1, optCg1; // .cg1.asm of each pipeline
};

// .ir/.opt1.ir -> CodeGen1 -> CodeGen2, read back through AsmReader
bool lower(TestContext& ctx, const std::string& irPath, const std::string& symPath, const std::string& base,
           AsmModule& cg1Out, AsmModule& cg2Out) {
    CodeGen1 cg1;
    CodeGen2 cg2;
    if (!cg1.generate(irPath, symPath) || !cg1.writeAsm(base + ".cg1.asm") || !cg2.generate(base + ".cg1.asm") ||
        !cg2.writeAsm(base + ".cg2.asm")) {
        ctx.fail(base + ": lowering failed: " + cg1.getErrorMessage() + cg2.getErrorMessage());
        return false;
    }
    AsmReader r1;
    AsmReader r2;
    const bool ok = r1.read(base + ".cg1.asm") && r2.read(base + ".cg2.asm");
    ctx.checkTrue(ok, base + ": lowered files valid (" + r1.getErrorMessage() + r2.getErrorMessage() + ")");
    cg1Out = r1.getModule();
    cg2Out = r2.getModule();
    return ok;
}

Built compile(TestContext& ctx, const std::string& source, const std::string& stem,
              const std::vector<std::string>& importSyms = {}) {
    Built b;
    b.stem = stem;
    const std::string base = kDir + "/" + stem;
    const std::string lex = base + ".lex", ast = base + ".ast";
    b.sym = base + ".sym";
    b.ir = base + ".ir";
    b.opt1 = base + ".opt1.ir";
    const std::string name = stem + ".citu";
    Lexer lexer(source, name);
    LexWriter lw;
    Parser parser;
    AstWriter aw;
    SemanticAnalyzer sa;
    IrBuilder ib;
    if (!lexer.scanTokens() || !lw.write(lex, name, lexer.getTokens()) || !parser.parseFromLexFile(lex) ||
        !aw.write(ast, parser.getSourceFilename(), parser.getAstNodes()) || !sa.analyze(ast, lex, importSyms) ||
        !sa.writeSym(b.sym) || !ib.build(ast, b.sym) || !ib.writeIr(b.ir)) {
        ctx.fail(stem + ": Phase 2-4B pipeline failed: " + lexer.getErrorMessage() + parser.getErrorMessage() +
                 sa.getErrorMessage() + ib.getErrorMessage());
        return b;
    }
    Optimizer1 opt;
    ctx.checkTrue(opt.optimize(b.ir, b.sym), stem + ": Optimizer1::optimize (" + opt.getErrorMessage() + ")");
    ctx.checkTrue(opt.writeOpt1(b.opt1), stem + ": Optimizer1::writeOpt1 (" + opt.getErrorMessage() + ")");
    ctx.checkTrue(!opt.hasError() && opt.getErrorCode().empty(), stem + ": no error recorded");
    b.stats = opt.getStats();
    // Both files re-read through IrReader with the .sym and node count
    SymReader sr;
    ctx.checkTrue(sr.read(b.sym), stem + ": .sym readable");
    ir_schema::Context c;
    c.symbols = &sr.getSymbolTable();
    c.totalAstNodes = static_cast<int>(sr.getSymbolTable().nodeTypes.size());
    IrReader r0;
    IrReader r1;
    ctx.checkTrue(r0.read(b.ir, c), stem + ": .ir valid");
    ctx.checkTrue(r1.read(b.opt1, c), stem + ": IrReader accepts the .opt1.ir (" + r1.getErrorMessage() + ")");
    ctx.checkEqual(r1.getFormatTag(), std::string("ICC_OPT1_IR"), stem + ": tag");
    ctx.checkEqual(r1.getSourceFilename(), name, stem + ": @SOURCE");
    b.before = r0.getInstructions();
    b.after = r1.getInstructions();
    ctx.checkTrue(b.after.size() <= b.before.size(), stem + ": never adds instructions");
    std::string raw;
    ctx.checkTrue(loadFileBinary(b.opt1, raw) && raw.find('\r') == std::string::npos, stem + ": LF only");
    // Determinism and idempotency
    Optimizer1 again;
    ctx.checkTrue(again.optimize(b.ir, b.sym) && again.writeOpt1(base + ".again.opt1.ir"), stem + ": second run");
    std::string raw2;
    ctx.checkTrue(loadFileBinary(base + ".again.opt1.ir", raw2) && raw2 == raw, stem + ": deterministic output");
    Optimizer1 twice;
    ctx.checkTrue(twice.optimize(b.opt1, b.sym) && twice.writeOpt1(base + ".twice.opt1.ir"),
                  stem + ": re-optimizing .opt1.ir (" + twice.getErrorMessage() + ")");
    std::string raw3;
    ctx.checkTrue(loadFileBinary(base + ".twice.opt1.ir", raw3) && raw3 == raw, stem + ": idempotent");
    b.ok = lower(ctx, b.ir, b.sym, base + ".unopt", b.unoptCg1, b.unopt) &&
           lower(ctx, b.opt1, b.sym, base + ".opt", b.optCg1, b.opt);
    // Every instruction the tested CodeGen paths emitted is executable by the interpreter
    for (const AsmModule* m : {&b.unoptCg1, &b.unopt, &b.optCg1, &b.opt}) {
        for (const AsmRecord& r : m->records) {
            if (r.recKind == "INS" && !asmemu::Machine::supports(r.field1)) {
                ctx.fail(stem + ": emulator does not support '" + r.nasmText + "'");
            }
        }
    }
    return b;
}

std::vector<IRInstruction> functionOf(const std::vector<IRInstruction>& ir, const std::string& fn) {
    std::vector<IRInstruction> out;
    bool in = false;
    for (const IRInstruction& i : ir) {
        if (i.opcode == "FUNC_BEGIN" && i.dest == "fn:" + fn) {
            in = true;
        }
        if (in) {
            out.push_back(i);
        }
        if (i.opcode == "FUNC_END" && in) {
            break;
        }
    }
    return out;
}

void checkBrief(TestContext& ctx, const std::vector<IRInstruction>& got, const std::vector<std::string>& expected,
                const std::string& label) {
    ctx.checkEqual(got.size(), expected.size(), label + ": instruction count");
    for (std::size_t i = 0; i < got.size() && i < expected.size(); ++i) {
        ctx.checkEqual(brief(got[i]), expected[i], label + " ir[" + std::to_string(i) + "]");
    }
}

bool hasOpcode(const std::vector<IRInstruction>& ir, const std::string& op) {
    for (const IRInstruction& i : ir) {
        if (i.opcode == op) return true;
    }
    return false;
}

uint32_t u(int32_t v) {
    return static_cast<uint32_t>(v);
}

// Both pipelines must run, agree, and (when given) return the independently computed value
void checkRun(TestContext& ctx, const Built& b, const std::string& func, const std::vector<uint32_t>& args,
              bool hasExpected, uint32_t expected, bool khali = false, const AsmModule* libUnopt = nullptr,
              const AsmModule* libOpt = nullptr) {
    if (!b.ok) {
        return;
    }
    std::string label = b.stem + " " + func + "(";
    for (std::size_t i = 0; i < args.size(); ++i) {
        label += (i ? "," : "") + std::to_string(static_cast<int32_t>(args[i]));
    }
    label += ")";
    std::vector<const AsmModule*> mu = {&b.unopt};
    std::vector<const AsmModule*> mo = {&b.opt};
    if (libUnopt) mu.insert(mu.begin(), libUnopt);
    if (libOpt) mo.insert(mo.begin(), libOpt);
    asmemu::Machine eu(mu);
    asmemu::Machine eo(mo);
    const asmemu::Result ru = eu.call(func, args);
    const asmemu::Result ro = eo.call(func, args);
    ctx.checkTrue(ru.ok, label + ": unoptimized pipeline runs (" + ru.error + ")");
    ctx.checkTrue(ro.ok, label + ": optimized pipeline runs (" + ro.error + ")");
    if (ru.ok && ro.ok && !khali) {
        ctx.checkEqual(ro.eax, ru.eax, label + ": optimized result equals unoptimized result");
        if (hasExpected) {
            ctx.checkEqual(ro.eax, expected, label + ": independently computed value");
        }
    }
    if (ru.ok && ro.ok) {
        ctx.checkTrue(ro.steps <= ru.steps, label + ": optimized code executes no more instructions");
    }
}

// O1: Section 5.5 audit_module.opt1.ir reproduced byte-for-byte
void testO1_AuditGolden(TestContext& ctx) {
    const Built b = compile(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(b.opt1, produced), "O1: produced readable");
    ctx.checkTrue(loadFileBinary("tests/golden/audit_module.opt1.ir", golden), "O1: golden readable");
    ctx.checkTrue(produced == stripCR(golden), "O1: audit_module.opt1.ir is byte-identical to the golden file");
    ctx.checkEqual(b.stats.deadStores, 1, "O1: the store to margin");
    ctx.checkEqual(b.stats.deadTemps, 2, "O1: SUB %t1 and CMP_NE %t0");
    ctx.checkEqual(b.stats.jumpsRemoved, 1, "O1: JMP_FALSE to the label that follows it");
    ctx.checkEqual(b.stats.labelsRemoved, 1, "O1: L_ENDIF_1 no longer referenced");
    checkRun(ctx, b, "auditRecord", {100}, false, 0, true);
    checkRun(ctx, b, "auditRecord", {7}, false, 0, true);
}

// O2: prog3_grades' deliberate dead store is removed and main still returns 143
void testO2_Prog3DeadStore(TestContext& ctx) {
    const Built b = compile(ctx, readFixture(ctx, "examples/prog3_grades.citu"), "prog3_grades");
    const std::vector<IRInstruction> audit = functionOf(b.after, "auditRecord");
    checkBrief(ctx, audit, {"FUNC_BEGIN khali fn:auditRecord @NONE @NONE", "RET_VOID khali @NONE @NONE @NONE",
                            "FUNC_END khali fn:auditRecord @NONE @NONE"}, "O2 auditRecord");
    ctx.checkEqual(b.before.size() - b.after.size(), static_cast<std::size_t>(5), "O2: exactly the 5 dead instructions");
    ctx.checkTrue(functionOf(b.after, "main").size() == functionOf(b.before, "main").size(), "O2: main unchanged");
    checkRun(ctx, b, "main", {}, true, 143);
    checkRun(ctx, b, "evaluateGrade", {80}, true, 'A');
}

// O3: constant propagation through locals and folding of ADD / MUL
void testO3_PropagationAndFolding(TestContext& ctx) {
    const char* src =
        "fn int32 cf ( ) shro\n"
        "    int32 x\n"
        "    int32 y\n"
        "    x medalo 5\n"
        "    y medalo x * 3 + 1\n"
        "    wapis y\n"
        "khtm\n";
    const Built b = compile(ctx, src, "o3_fold");
    checkBrief(ctx, b.after, {"FUNC_BEGIN int32 fn:cf @NONE @NONE", "RET int32 @NONE lit:16 @NONE",
                              "FUNC_END int32 fn:cf @NONE @NONE"}, "O3");
    ctx.checkTrue(b.stats.propagated >= 3 && b.stats.deadTemps == 2 && b.stats.deadStores == 2, "O3: statistics");
    checkRun(ctx, b, "cf", {}, true, 16);
}

// O4: width-, sign- and overflow-exact folding (Section 3.4 rule 3)
void testO4_WidthAndSign(TestContext& ctx) {
    const char* src =
        "fn int16 w16 ( ) shro\n    int16 a\n    a medalo 32767\n    a medalo a + 1\n    wapis a\nkhtm\n"
        "fn uint16 wu16 ( ) shro\n    uint16 a\n    a medalo 65535\n    a medalo a + 1\n    wapis a\nkhtm\n"
        "fn uint32 wu32 ( ) shro\n    uint32 b\n    b medalo 0\n    b medalo b - 1\n    wapis b\nkhtm\n"
        "fn int32 w32 ( ) shro\n    int32 c\n    c medalo 2147483647\n    c medalo c + 1\n    wapis c\nkhtm\n"
        "fn int16 m16 ( ) shro\n    int16 d\n    d medalo 300\n    d medalo d * 300\n    wapis d\nkhtm\n"
        "fn int32 cmpu ( ) shro\n    uint32 b\n    int32 r\n    b medalo 0\n    b medalo b - 1\n    r medalo 0\n"
        "    agar ( b > 1 ) shro\n        r medalo 1\n    khtm\n    wapis r\nkhtm\n"
        "fn int32 cmps ( ) shro\n    int32 c\n    int32 r\n    c medalo 0 - 1\n    r medalo 0\n"
        "    agar ( c > 1 ) shro\n        r medalo 1\n    khtm\n    wapis r\nkhtm\n"
        "fn int32 cmpc ( ) shro\n    char ch\n    int32 r\n    ch medalo 'z'\n    r medalo 0\n"
        "    agar ( ch > 'a' ) shro\n        r medalo 7\n    khtm\n    wapis r\nkhtm\n";
    const Built b = compile(ctx, src, "o4_width");
    struct Case { const char* fn; const char* lit; uint32_t value; };
    const std::vector<Case> cases = {
        {"w16", "lit:-32768", u(-32768)}, {"wu16", "lit:0", 0u}, {"wu32", "lit:4294967295", 4294967295u},
        {"w32", "lit:-2147483648", 0x80000000u}, {"m16", "lit:24464", 24464u},   // 90000 mod 65536
        {"cmpu", "lit:1", 1u},       // 4294967295 > 1 unsigned
        {"cmps", "lit:0", 0u},       // -1 > 1 signed is false
        {"cmpc", "lit:7", 7u}        // 'z' > 'a'
    };
    for (const Case& c : cases) {
        const std::vector<IRInstruction> f = functionOf(b.after, c.fn);
        ctx.checkTrue(f.size() == 3 && f[1].opcode == "RET" && f[1].arg1 == c.lit,
                      std::string("O4: ") + c.fn + " folds to RET " + c.lit);
        checkRun(ctx, b, c.fn, {}, true, c.value);
    }
}

// O5: DIV is never folded and never deleted, even with constant operands, a zero
// divisor or an unused result; a division by zero still faults
void testO5_DivisionPreserved(TestContext& ctx) {
    const char* src =
        "fn int32 dz ( ) shro\n    int32 z\n    z medalo 0\n    wapis 10 / z\nkhtm\n"
        "fn int32 dk ( int32 a ) shro\n    int32 y\n    y medalo a / 2\n    wapis 1\nkhtm\n"
        "fn int32 dc ( ) shro\n    int32 z\n    z medalo 4\n    wapis 100 / z\nkhtm\n";
    const Built b = compile(ctx, src, "o5_div");
    const std::vector<IRInstruction> dz = functionOf(b.after, "dz");
    ctx.checkTrue(dz.size() > 2 && dz[1].opcode == "DIV" && dz[1].arg1 == "lit:10" && dz[1].arg2 == "lit:0",
                  "O5: DIV by a propagated zero is kept, not folded");
    const std::vector<IRInstruction> dk = functionOf(b.after, "dk");
    ctx.checkTrue(hasOpcode(dk, "DIV") && !hasOpcode(dk, "ASSIGN"), "O5: unused DIV kept, dead store y removed");
    const std::vector<IRInstruction> dc = functionOf(b.after, "dc");
    ctx.checkTrue(dc.size() > 2 && dc[1].opcode == "DIV" && dc[1].arg1 == "lit:100" && dc[1].arg2 == "lit:4",
                  "O5: DIV of two constants is not folded");
    if (b.ok) {
        asmemu::Machine eu({&b.unopt});
        asmemu::Machine eo({&b.opt});
        const asmemu::Result ru = eu.call("dz", {});
        const asmemu::Result ro = eo.call("dz", {});
        ctx.checkTrue(!ru.ok && !ro.ok && ru.error == ro.error && ro.error.find("#DE") == 0,
                      "O5: both pipelines fault with #DE (" + ro.error + ")");
    }
    checkRun(ctx, b, "dk", {u(7)}, true, 1);
    checkRun(ctx, b, "dc", {}, true, 25);
}

// O6: the Section 5.5 algebraic identities
void testO6_Identities(TestContext& ctx) {
    const char* src =
        "fn int32 idn ( int32 x ) shro\n"
        "    int32 r\n"
        "    r medalo x + 0\n"
        "    r medalo r - 0\n"
        "    r medalo r * 1\n"
        "    r medalo r / 1\n"
        "    r medalo 0 + r\n"
        "    r medalo 1 * r\n"
        "    wapis r * 0 + r\n"
        "khtm\n";
    const Built b = compile(ctx, src, "o6_ident");
    const std::vector<IRInstruction> f = functionOf(b.after, "idn");
    for (const char* op : {"ADD", "SUB", "MUL", "DIV"}) {
        ctx.checkTrue(!hasOpcode(f, op), std::string("O6: no ") + op + " remains");
    }
    ctx.checkEqual(b.stats.identities, 7, "O6: seven identities (x*0 folds to a constant)");
    bool tagged = false;
    for (const IRInstruction& i : f) {
        tagged = tagged || (i.opcode == "ASSIGN" && i.comment.find("(identity)") != std::string::npos);
    }
    ctx.checkTrue(tagged, "O6: rewritten instructions are marked in COMMENT");
    for (int32_t x : {0, 5, -3, 2147483647}) {
        checkRun(ctx, b, "idn", {u(x)}, true, u(x));
    }
}

// O7: JMP_FALSE on a constant, unreachable code, jumps to the next instruction
void testO7_BranchesAndUnreachable(TestContext& ctx) {
    const char* src =
        "fn int32 bf ( ) shro\n"
        "    int32 r\n"
        "    agar ( 1 = 1 ) shro\n        r medalo 1\n    khtm magar shro\n        r medalo 2\n    khtm\n"
        "    jabtak ( 0 ) shro\n        r medalo 9\n    khtm\n"
        "    wapis r\n"
        "khtm\n"
        "fn int32 inf ( ) shro\n"
        "    jabtak ( 1 ) shro\n    khtm\n"
        "    wapis 0\n"
        "khtm\n";
    const Built b = compile(ctx, src, "o7_branch");
    checkBrief(ctx, functionOf(b.after, "bf"), {"FUNC_BEGIN int32 fn:bf @NONE @NONE", "RET int32 @NONE lit:1 @NONE",
                                                "FUNC_END int32 fn:bf @NONE @NONE"}, "O7 bf");
    ctx.checkEqual(b.stats.branchesFolded, 3, "O7: three constant conditions (1 = 1, jabtak 0, jabtak 1)");
    ctx.checkTrue(b.stats.unreachableRemoved > 0, "O7: unreachable code removed");
    // An infinite loop: its exit is unreachable, but the final RET stays (Rule 5)
    checkBrief(ctx, functionOf(b.after, "inf"), {"FUNC_BEGIN int32 fn:inf @NONE @NONE",
                                                 "LABEL @NONE lbl:L_WHILE_3 @NONE @NONE",
                                                 "JMP @NONE lbl:L_WHILE_3 @NONE @NONE",
                                                 "RET int32 @NONE lit:0 @NONE",
                                                 "FUNC_END int32 fn:inf @NONE @NONE"}, "O7 inf");
    checkRun(ctx, b, "bf", {}, true, 1);
}

// O8: values that differ by path are never treated as constants
void testO8_ControlFlowSafety(TestContext& ctx) {
    const char* src =
        "fn int32 br ( int32 a ) shro\n    int32 x\n    x medalo 1\n"
        "    agar ( a > 0 ) shro\n        x medalo 2\n    khtm\n    wapis x\nkhtm\n"
        "fn int32 lp ( ) shro\n    int32 i\n    i medalo 0\n"
        "    jabtak ( i < 3 ) shro\n        i medalo i + 1\n    khtm\n    wapis i\nkhtm\n"
        "fn int32 same ( int32 a ) shro\n    int32 x\n"
        "    agar ( a > 0 ) shro\n        x medalo 4\n    khtm magar shro\n        x medalo 4\n    khtm\n"
        "    wapis x\nkhtm\n";
    const Built b = compile(ctx, src, "o8_flow");
    const std::vector<IRInstruction> br = functionOf(b.after, "br");
    ctx.checkTrue(br.size() >= 2 && br[br.size() - 2].opcode == "RET" && br[br.size() - 2].arg1 == "sym:1:x",
                  "O8: x after the agar merge is not a constant");
    ctx.checkTrue(hasOpcode(br, "JMP_FALSE"), "O8: the branch is kept");
    const std::vector<IRInstruction> lp = functionOf(b.after, "lp");
    bool cmpKept = false;
    for (const IRInstruction& i : lp) {
        cmpKept = cmpKept || (i.opcode == "CMP_LT" && i.arg1 == "sym:2:i");
    }
    ctx.checkTrue(cmpKept, "O8: the loop condition still reads i (not the entry value 0)");
    ctx.checkTrue(lp.size() >= 2 && lp[lp.size() - 2].arg1 == "sym:2:i", "O8: i after the loop is not a constant");
    const std::vector<IRInstruction> same = functionOf(b.after, "same");
    ctx.checkTrue(same.size() >= 2 && same[same.size() - 2].arg1 == "lit:4",
                  "O8: both paths assign 4, so the merge knows x = 4");
    for (int32_t a : {-5, 0, 9}) {
        checkRun(ctx, b, "br", {u(a)}, true, a > 0 ? 2u : 1u);
        checkRun(ctx, b, "same", {u(a)}, true, 4u);
    }
    checkRun(ctx, b, "lp", {}, true, 3);
}

// O9: calls, their order and live struct stores are preserved
void testO9_SideEffects(TestContext& ctx) {
    const char* src =
        "struct S shro\n    int32 f\nkhtm\n"
        "fn int32 cnt ( int32 v ) shro\n    wapis v + 1\nkhtm\n"
        "fn khali tick ( int32 v ) shro\n    wapis khali\nkhtm\n"
        "fn int32 se ( int32 a ) shro\n"
        "    struct S kept\n    struct S gone\n    int32 unused\n"
        "    cnt ( a )\n    tick ( 1 )\n    unused medalo cnt ( 2 )\n"
        "    kept.f medalo a\n    gone.f medalo a * 2\n    tick ( 3 )\n"
        "    wapis kept.f\n"
        "khtm\n";
    const Built b = compile(ctx, src, "o9_effects");
    auto calls = [](const std::vector<IRInstruction>& f) {
        std::string s;
        for (const IRInstruction& i : f) {
            if (i.opcode == "CALL" || i.opcode == "CALL_VOID" || i.opcode == "PARAM") {
                s += i.opcode + ":" + i.arg1 + " ";
            }
        }
        return s;
    };
    const std::vector<IRInstruction> before = functionOf(b.before, "se");
    const std::vector<IRInstruction> after = functionOf(b.after, "se");
    ctx.checkEqual(calls(after), calls(before), "O9: every call, argument and their order preserved");
    int keptStores = 0;
    int goneStores = 0;
    for (const IRInstruction& i : after) {
        keptStores += (i.opcode == "FIELD_STORE" && i.dest == "sym:3:kept") ? 1 : 0;
        goneStores += (i.opcode == "FIELD_STORE" && i.dest == "sym:4:gone") ? 1 : 0;
    }
    ctx.checkEqual(keptStores, 1, "O9: store to a struct that is read later is kept");
    ctx.checkEqual(goneStores, 0, "O9: store to a never-read struct is removed");
    ctx.checkTrue(!hasOpcode(after, "MUL"), "O9: the dead a * 2 is removed");
    bool unusedAssign = false;
    for (const IRInstruction& i : after) {
        unusedAssign = unusedAssign || (i.opcode == "ASSIGN" && i.dest == "sym:5:unused");
    }
    ctx.checkTrue(!unusedAssign, "O9: the dead store to 'unused' is removed, its CALL kept");
    for (int32_t a : {0, 6, -2}) {
        checkRun(ctx, b, "se", {u(a)}, true, u(a));
    }
}

// O10: all eight programs, differential + independent values, temporary gaps
void testO10_AllPrograms(TestContext& ctx) {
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
    checkRun(ctx, p2, "main", {}, true, 0);
    checkRun(ctx, p2, "computeBonus", {4000, 1}, true, 2000);
    checkRun(ctx, p2, "computeBonus", {4000, 2}, true, 1000);
    checkRun(ctx, p3, "main", {}, true, 143);
    checkRun(ctx, mr, "main", {}, true, 0);
    for (uint32_t base : {0u, 9u, 4294967295u}) {
        checkRun(ctx, ch, "computeHalf", {base}, true, base / 2);
    }
    checkRun(ctx, am, "auditRecord", {3}, false, 0, true);
    checkRun(ctx, app, "main", {}, true, 7, false, &lib.unopt, &lib.opt);
    // Unchanged modules stay identical apart from the format tag
    for (const Built* b : {&p1, &p2, &mr, &ch, &lib, &app}) {
        bool same = b->before.size() == b->after.size();
        for (std::size_t i = 0; same && i < b->before.size(); ++i) {
            same = brief(b->before[i]) == brief(b->after[i]) && b->before[i].comment == b->after[i].comment;
        }
        ctx.checkTrue(same, b->stem + ": nothing optimizable, IR unchanged");
    }
    // A module with a temporary-number gap (%t1 defined, %t0 deleted) still lowers and runs:
    // 2 * k folds to 6 (k = 3), its %t0 is removed, and %t1 = 6 + a survives
    const char* gaps =
        "fn int32 g ( int32 a ) shro\n    int32 k\n    k medalo 3\n    wapis 2 * k + a\nkhtm\n";
    const Built gb = compile(ctx, gaps, "o10_gaps");
    std::set<std::string> temps;
    for (const IRInstruction& i : gb.after) {
        if (i.dest.compare(0, 2, "%t") == 0) {
            temps.insert(i.dest);
        }
    }
    ctx.checkTrue(temps.count("%t1") == 1 && temps.count("%t0") == 0,
                  "O10: the optimized IR defines %t1 without %t0 (a numbering gap)");
    checkRun(ctx, gb, "g", {u(4)}, true, 10);
}

// Writes `ir` as an .opt1.ir next to `b`, lowers it and runs func(args)
asmemu::Result runMutated(TestContext& ctx, const Built& b, std::vector<IRInstruction> ir, const std::string& tag,
                          const std::string& func, const std::vector<uint32_t>& args) {
    for (std::size_t i = 0; i < ir.size(); ++i) {
        ir[i].irId = static_cast<int>(i);
    }
    SymReader sr;
    sr.read(b.sym);
    ir_schema::Context c;
    c.symbols = &sr.getSymbolTable();
    const std::string base = kDir + "/" + b.stem + "." + tag;
    IrWriter w;
    asmemu::Result r;
    AsmModule cg1;
    AsmModule cg2;
    if (!w.write(base + ".opt1.ir", "ICC_OPT1_IR", b.stem + ".citu", ir, c) ||
        !lower(ctx, base + ".opt1.ir", b.sym, base, cg1, cg2)) {
        ctx.fail(tag + ": mutated IR could not be written or lowered: " + w.getErrorMessage());
        return r;
    }
    asmemu::Machine m({&cg2});
    return m.call(func, args);
}

// O11: the differential harness detects a wrong constant and a missing instruction
void testO11_HarnessDetectsMutations(TestContext& ctx) {
    const char* src =
        "fn int32 cf ( ) shro\n    int32 x\n    int32 y\n    x medalo 5\n    y medalo x * 3 + 1\n    wapis y\nkhtm\n"
        "fn int32 br ( int32 a ) shro\n    int32 x\n    x medalo 1\n"
        "    agar ( a > 0 ) shro\n        x medalo 2\n    khtm\n    wapis x\nkhtm\n";
    const Built b = compile(ctx, src, "o11_mut");
    if (!b.ok) {
        return;
    }
    asmemu::Machine eu({&b.unopt});
    std::vector<IRInstruction> wrong = b.after;
    bool changed = false;
    for (IRInstruction& i : wrong) {
        if (i.opcode == "RET" && i.arg1 == "lit:16") {
            i.arg1 = "lit:17";
            changed = true;
        }
    }
    ctx.checkTrue(changed, "O11: corrupted the folded constant");
    const asmemu::Result r1 = runMutated(ctx, b, wrong, "wrongconst", "cf", {});
    ctx.checkTrue(r1.ok && r1.eax != eu.call("cf", {}).eax, "O11: a wrong folded constant is detected");
    std::vector<IRInstruction> missing;
    bool dropped = false;
    for (const IRInstruction& i : b.after) {
        if (!dropped && i.opcode == "ASSIGN" && i.dest == "sym:3:x" && i.arg1 == "lit:2") {
            dropped = true;
            continue;
        }
        missing.push_back(i);
    }
    ctx.checkTrue(dropped, "O11: dropped the store on the agar path");
    const asmemu::Result r2 = runMutated(ctx, b, missing, "missing", "br", {u(5)});
    ctx.checkTrue(r2.ok && r2.eax != eu.call("br", {u(5)}).eax, "O11: a missing instruction is detected");
}

// O12: failures and instance reuse
void testO12_FailuresAndReuse(TestContext& ctx) {
    const Built am = compile(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    const std::string src = readFixture(ctx, "tests/fixtures/min_return.citu");
    const Built ta = compile(ctx, src, "twinA");
    const Built tb = compile(ctx, src, "twinB");
    if (!am.ok || !ta.ok || !tb.ok) {
        return;
    }
    auto expectFail = [&](const std::string& ir, const std::string& sym, const std::string& label) {
        Optimizer1 o;
        ctx.checkTrue(!o.optimize(ir, sym), label + ": optimize must fail");
        ctx.checkTrue(o.hasError() && !o.getErrorMessage().empty(), label + ": diagnostic recorded");
        const std::string code = o.getErrorCode();
        ctx.checkTrue(o.getInstructions().empty() && o.getSourceFilename().empty(), label + ": no partial state");
        ctx.checkTrue(!o.writeOpt1(kDir + "/never.opt1.ir"), label + ": writeOpt1 refused");
        ctx.checkTrue(!fileExists(kDir + "/never.opt1.ir"), label + ": no file written");
        return code;
    };
    ctx.checkEqual(expectFail(kDir + "/absent.ir", am.sym, "O12_missing_ir"), std::string(""), "O12: OS error");
    ctx.checkEqual(expectFail(am.ir, kDir + "/absent.sym", "O12_missing_sym"), std::string(""), "O12: OS error");
    ctx.checkEqual(expectFail(ta.ir, tb.sym, "O12_source_mismatch"), kInv, "O12: .ir/.sym @SOURCE differ");
    ctx.checkEqual(expectFail(am.ir, ta.sym, "O12_wrong_sym"), kInv, "O12: .ir does not match another .sym");
    std::string text;
    ctx.checkTrue(loadFileBinary(am.ir, text), "O12: read .ir");
    const std::string bad = kDir + "/bad.ir";
    ctx.checkTrue(writeRawFileBinary(bad, mutate(ctx, text, "@TOTAL_IR_INSTRS | 8", "@TOTAL_IR_INSTRS | 9", "O12")),
                  "O12: write malformed .ir");
    ctx.checkEqual(expectFail(bad, am.sym, "O12_malformed"), std::string("FATAL_IO_COUNT_MISMATCH"),
                   "O12: IrReader error propagated");
    std::remove(bad.c_str());
    Optimizer1 fresh;
    ctx.checkTrue(!fresh.writeOpt1(kDir + "/never.opt1.ir"), "O12: writeOpt1 without optimize refused");
    Optimizer1 o;
    ctx.checkTrue(o.optimize(ta.ir, ta.sym), "O12: first run");
    ctx.checkTrue(!o.optimize(ta.ir, tb.sym), "O12: failing run");
    ctx.checkTrue(o.getInstructions().empty() && o.getStats().deadTemps == 0, "O12: failure clears state");
    ctx.checkTrue(o.optimize(am.ir, am.sym), "O12: recovery run (" + o.getErrorMessage() + ")");
    ctx.checkTrue(!o.hasError() && o.getErrorCode().empty() && o.getErrorMessage().empty(), "O12: error state reset");
    ctx.checkTrue(!o.writeOpt1(kDir + "/no_such_dir/x.opt1.ir"), "O12: write into a missing directory fails");
    ctx.checkEqual(o.getErrorCode(), std::string(""), "O12: OS write failure has empty code");
    ctx.checkTrue(o.writeOpt1(kDir + "/reuse.opt1.ir"), "O12: write after recovery");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(kDir + "/reuse.opt1.ir", produced) &&
                  loadFileBinary("tests/golden/audit_module.opt1.ir", golden) && produced == stripCR(golden),
                  "O12: reused instance reproduces audit_module.opt1.ir byte-for-byte");
}

} // namespace

int main() {
    ICC_O1_MKDIR("build");
    ICC_O1_MKDIR(kDir.c_str());
    return runSuite("ICC Phase 6 Optimizer 1 Test Suite", {
        {"O1_Audit_Module_Golden_Byte_For_Byte", testO1_AuditGolden},
        {"O2_Prog3_Dead_Store_Main_Still_143", testO2_Prog3DeadStore},
        {"O3_Constant_Propagation_And_Folding", testO3_PropagationAndFolding},
        {"O4_Width_Sign_And_Overflow_Exact_Folding", testO4_WidthAndSign},
        {"O5_Division_Never_Folded_Or_Deleted", testO5_DivisionPreserved},
        {"O6_Algebraic_Identities", testO6_Identities},
        {"O7_Constant_Branches_And_Unreachable_Code", testO7_BranchesAndUnreachable},
        {"O8_Control_Flow_Merge_And_Loop_Safety", testO8_ControlFlowSafety},
        {"O9_Calls_Order_And_Live_Stores_Preserved", testO9_SideEffects},
        {"O10_All_Programs_Differential_And_Gaps", testO10_AllPrograms},
        {"O11_Harness_Detects_Mutations", testO11_HarnessDetectsMutations},
        {"O12_Failures_And_Instance_Reuse", testO12_FailuresAndReuse}
    });
}
