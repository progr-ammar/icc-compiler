// Phase 8: Linker test suite (Specification v1.4, Section 5.7 and its Phase 8 resolutions).
// Run from the repository root (reads examples/, tests/fixtures/ and tests/golden/,
// writes build/test_linker/). Needs no external tool: nasm / gcc are exercised by
// `make integration` only.
//
// Every module goes through the real file-decoupled pipeline up to .opt2.asm + .sym;
// the Linker reads only those files. Linked programs are executed from _start by the
// x86 interpreter of tests/asm_emulator.h (call _ExitProcess@4 ends the run with the
// pushed exit code) and compared with the modules' own main.

#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define ICC_LK_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ICC_LK_MKDIR(path) mkdir(path, 0755)
#endif

#include "asm.h"
#include "asm_emulator.h"
#include "asm_reader.h"
#include "asm_test_support.h"
#include "ast_writer.h"
#include "codegen1.h"
#include "codegen2.h"
#include "ir_builder.h"
#include "lex_writer.h"
#include "lexer.h"
#include "linker.h"
#include "optimizer1.h"
#include "optimizer2.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym_test_support.h"

using namespace symtest;
using namespace asmtest;

namespace {

const std::string kDir = "build/test_linker";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";

std::string readFixture(TestContext& ctx, const std::string& path) {
    std::string s;
    ctx.checkTrue(loadFileBinary(path, s), "read " + path + " (run from repo root)");
    return s;
}

// Phases 2-7 on disk for one module: <stem>.opt2.asm and <stem>.sym
Linker::Unit compile(TestContext& ctx, const std::string& source, const std::string& stem,
                     const std::vector<std::string>& importSyms = {}) {
    const std::string base = kDir + "/" + stem;
    const std::string lex = base + ".lex", ast = base + ".ast", ir = base + ".ir", opt1 = base + ".opt1.ir",
                      cg1 = base + ".cg1.asm", cg2 = base + ".cg2.asm";
    Linker::Unit u{base + ".opt2.asm", base + ".sym"};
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
    Optimizer2 o2;
    if (!lexer.scanTokens() || !lw.write(lex, name, lexer.getTokens()) || !parser.parseFromLexFile(lex) ||
        !aw.write(ast, parser.getSourceFilename(), parser.getAstNodes()) || !sa.analyze(ast, lex, importSyms) ||
        !sa.writeSym(u.symPath) || !ib.build(ast, u.symPath) || !ib.writeIr(ir) || !o1.optimize(ir, u.symPath) ||
        !o1.writeOpt1(opt1) || !c1.generate(opt1, u.symPath) || !c1.writeAsm(cg1) || !c2.generate(cg1) ||
        !c2.writeAsm(cg2) || !o2.optimize(cg2) || !o2.writeAsm(u.opt2Path)) {
        ctx.fail(stem + ": Phase 2-7 pipeline failed: " + lexer.getErrorMessage() + parser.getErrorMessage() +
                 sa.getErrorMessage() + ib.getErrorMessage() + o1.getErrorMessage() + c1.getErrorMessage() +
                 c2.getErrorMessage() + o2.getErrorMessage());
    }
    return u;
}

AsmModule readAsm(TestContext& ctx, const std::string& path) {
    AsmReader r;
    ctx.checkTrue(r.read(path), "AsmReader accepts " + path + " (" + r.getErrorMessage() + ")");
    return r.getModule();
}

// Links, writes, re-reads; checks determinism. Returns the module read from disk.
AsmModule linkOk(TestContext& ctx, const std::vector<Linker::Unit>& units, const std::string& out) {
    Linker l;
    ctx.checkTrue(l.link(units), out + ": link (" + l.getErrorMessage() + ")");
    ctx.checkTrue(l.writeLinked(kDir + "/" + out + ".linked.asm"), out + ": write (" + l.getErrorMessage() + ")");
    ctx.checkTrue(!l.hasError() && l.getErrorCode().empty(), out + ": no error recorded");
    const AsmModule m = readAsm(ctx, kDir + "/" + out + ".linked.asm");
    ctx.checkEqual(m.format, std::string("ICC_LINKED_ASM"), out + ": tag");
    checkModulesEqual(ctx, m, l.getModule(), out + " (disk vs memory)");
    Linker again;
    std::string a;
    std::string b;
    ctx.checkTrue(again.link(units) && again.writeLinked(kDir + "/" + out + ".again.linked.asm") &&
                  loadFileBinary(kDir + "/" + out + ".linked.asm", a) &&
                  loadFileBinary(kDir + "/" + out + ".again.linked.asm", b) && a == b, out + ": deterministic");
    // No instruction of a module is changed: every module INS appears, in order, in the linked file
    std::vector<std::string> linkedIns;
    for (const AsmRecord& r : m.records) {
        if (r.recKind == "INS") linkedIns.push_back(r.field1 + " " + r.field3 + " " + r.dataType);
    }
    std::size_t k = 0;
    for (const Linker::Unit& u : units) {
        const AsmModule mod = readAsm(ctx, u.opt2Path);
        for (const AsmRecord& r : mod.records) {
            if (r.recKind != "INS") continue;
            const std::string key = r.field1 + " " + r.field3 + " " + r.dataType;
            while (k < linkedIns.size() && linkedIns[k] != key) ++k;
            ctx.checkTrue(k < linkedIns.size(), out + ": module instruction '" + r.nasmText + "' kept in order");
            ++k;
        }
    }
    return m;
}

// Runs _start of the linked program (ends through _ExitProcess@4)
asmemu::Result runStart(const AsmModule& linked) {
    asmemu::Machine m({&linked});
    return m.call("_start", {});
}

void checkExit(TestContext& ctx, const AsmModule& linked, uint32_t expected, const std::string& label) {
    const asmemu::Result r = runStart(linked);
    ctx.checkTrue(r.ok && r.exited, label + ": _start runs and ends in _ExitProcess@4 (" + r.error + ")");
    ctx.checkEqual(r.eax, expected, label + ": process exit code");
}

// main of the linked program equals main of the unlinked modules
void checkSameMain(TestContext& ctx, const AsmModule& linked, const std::vector<Linker::Unit>& units,
                   const std::string& label) {
    std::vector<AsmModule> mods;
    for (const Linker::Unit& u : units) mods.push_back(readAsm(ctx, u.opt2Path));
    std::vector<const AsmModule*> ptrs;
    for (const AsmModule& m : mods) ptrs.push_back(&m);
    asmemu::Machine unlinked(ptrs);
    asmemu::Machine merged({&linked});
    const asmemu::Result a = unlinked.call("main", {});
    const asmemu::Result b = merged.call("main", {});
    ctx.checkTrue(a.ok && b.ok && a.eax == b.eax && a.steps == b.steps,
                  label + ": linked main behaves exactly like the modules' main (" + a.error + b.error + ")");
}

// K1: Section 5.7-C min_return.linked.asm byte-for-byte, and executed from _start
void testK1_Golden(TestContext& ctx) {
    const Linker::Unit u = compile(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    const AsmModule m = linkOk(ctx, {u}, "min_return");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(kDir + "/min_return.linked.asm", produced) &&
                  loadFileBinary("tests/golden/min_return.linked.asm", golden), "K1: files readable");
    ctx.checkTrue(produced == stripCR(golden), "K1: min_return.linked.asm is byte-identical to the golden file");
    checkExit(ctx, m, 0, "K1 min_return");
}

// K2: two-file program -- header, dropped extern, memory maps, _start
void testK2_MultiFile(TestContext& ctx) {
    const Linker::Unit lib = compile(ctx, readFixture(ctx, "tests/fixtures/multi_lib.citu"), "multi_lib");
    const Linker::Unit app = compile(ctx, readFixture(ctx, "tests/fixtures/multi_app.citu"), "multi_app", {lib.symPath});
    const AsmModule m = linkOk(ctx, {lib, app}, "multi");
    ctx.checkEqual(m.source, std::string("multi_lib.citu,multi_app.citu"), "K2: @SOURCE lists the modules in order");
    std::vector<std::string> head;
    for (std::size_t i = 0; i < 5 && i < m.records.size(); ++i) head.push_back(m.records[i].nasmText);
    ctx.checkTrue(head == (std::vector<std::string>{"section .text", "extern _ExitProcess@4", "global _start",
                                                    "global manhattan", "global main"}),
                  "K2: section, extern, global _start, then every global in module order");
    for (const AsmRecord& r : m.records) {
        ctx.checkTrue(!(r.recKind == "DIR" && r.field2 == "manhattan" && r.field1 == "EXTERN"),
                      "K2: extern manhattan dropped (defined by multi_lib)");
    }
    ctx.checkEqual(m.memStructs.size(), static_cast<std::size_t>(1), "K2: struct Point de-duplicated");
    ctx.checkEqual(m.memSyms.size(), static_cast<std::size_t>(3), "K2: a, b, p");
    for (std::size_t i = 0; i < m.memSyms.size(); ++i) {
        ctx.checkEqual(m.memSyms[i].symId, static_cast<int>(i), "K2: SYM_ID renumbered from 0");
    }
    ctx.checkTrue(m.memTemps.size() == 1 && m.memTemps[0].enclosingFunc == "main" && m.memTemps[0].ebpOffset == -12,
                  "K2: multi_app's retained %t0 copied unchanged");
    const AsmRecord& last = m.records.back();
    ctx.checkTrue(last.nasmText == "call _ExitProcess@4" && last.dataType == "khali" && last.astNodeId == -1,
                  "K2: _start ends in call _ExitProcess@4");
    checkExit(ctx, m, 7, "K2 multi");
    checkSameMain(ctx, m, {lib, app}, "K2");
}

// K3: branch labels of two modules collide unless prefixed M<m>_
void testK3_LabelCollision(TestContext& ctx) {
    const char* a =
        "fn int32 fa ( int32 x ) shro\n    int32 r\n    r medalo 0\n"
        "    agar ( x > 0 ) shro\n        r medalo 1\n    khtm\n"
        "    jabtak ( r < 3 ) shro\n        r medalo r + 1\n    khtm\n    wapis r\nkhtm\n";
    const char* b =
        "fn int32 main ( ) shro\n    int32 s\n    s medalo 0\n"
        "    agar ( fa ( 2 ) = 3 ) shro\n        s medalo 10\n    khtm\n"
        "    jabtak ( s < 13 ) shro\n        s medalo s + 1\n    khtm\n    wapis s\nkhtm\n";
    const Linker::Unit ua = compile(ctx, a, "lab_a");
    const Linker::Unit ub = compile(ctx, b, "lab_b", {ua.symPath});
    const AsmModule ma = readAsm(ctx, ua.opt2Path);
    const AsmModule mb = readAsm(ctx, ub.opt2Path);
    std::set<std::string> la;
    std::set<std::string> lb;
    for (const AsmRecord& r : ma.records) if (r.recKind == "LBL" && r.field2 == "BRANCH_TARGET") la.insert(r.field1);
    for (const AsmRecord& r : mb.records) if (r.recKind == "LBL" && r.field2 == "BRANCH_TARGET") lb.insert(r.field1);
    ctx.checkTrue(la.count("L_ENDIF_1") && lb.count("L_ENDIF_1") && la.count("L_WHILE_2") && lb.count("L_WHILE_2"),
                  "K3: both modules define L_ENDIF_1 and L_WHILE_2");
    const AsmModule m = linkOk(ctx, {ua, ub}, "labels");
    std::set<std::string> labels;
    for (const AsmRecord& r : m.records) {
        if (r.recKind == "LBL" && r.field2 == "BRANCH_TARGET") {
            labels.insert(r.field1);
            ctx.checkTrue(r.field1.compare(0, 3, "M0_") == 0 || r.field1.compare(0, 3, "M1_") == 0,
                          "K3: branch label " + r.field1 + " carries its module prefix");
        }
    }
    for (const char* l : {"M0_L_ENDIF_1", "M1_L_ENDIF_1", "M0_L_WHILE_2", "M1_L_WHILE_2"}) {
        ctx.checkTrue(labels.count(l) == 1, std::string("K3: ") + l);
    }
    for (const AsmRecord& r : m.records) {
        if (r.recKind == "INS" && (r.field1 == "je" || r.field1 == "jmp")) {
            ctx.checkTrue(labels.count(r.field2) == 1 && r.nasmText == r.field1 + " " + r.field2,
                          "K3: jump " + r.nasmText + " targets its module's prefixed label");
        }
    }
    checkExit(ctx, m, 13, "K3 labels");
    checkSameMain(ctx, m, {ua, ub}, "K3");
}

// K4: every sample program, executed from _start
void testK4_AllPrograms(TestContext& ctx) {
    struct P { const char* path; const char* stem; uint32_t exitCode; };
    for (const P& p : {P{"examples/prog1_geometry.citu", "prog1_geometry", 100},
                       P{"examples/prog2_payroll.citu", "prog2_payroll", 0},
                       P{"examples/prog3_grades.citu", "prog3_grades", 143},
                       P{"tests/fixtures/min_return.citu", "min_return", 0}}) {
        const Linker::Unit u = compile(ctx, readFixture(ctx, p.path), p.stem);
        const AsmModule m = linkOk(ctx, {u}, std::string(p.stem) + "_prog");
        checkExit(ctx, m, p.exitCode, p.stem);
        checkSameMain(ctx, m, {u}, p.stem);
        ctx.checkEqual(m.memTemps.size(), readAsm(ctx, u.opt2Path).memTemps.size(), std::string(p.stem) + ": @MEM_TEMP copied");
    }
}

std::string expectFail(TestContext& ctx, const std::vector<Linker::Unit>& units, const std::string& label) {
    Linker l;
    const std::string out = kDir + "/never.linked.asm";
    std::remove(out.c_str());
    ctx.checkTrue(!l.link(units), label + ": link must fail");
    ctx.checkTrue(l.hasError() && !l.getErrorMessage().empty(), label + ": diagnostic recorded (" + l.getErrorMessage() + ")");
    const std::string code = l.getErrorCode();
    ctx.checkTrue(l.getModule().records.empty(), label + ": no partial module");
    ctx.checkTrue(!l.writeLinked(out), label + ": writeLinked refused");
    ctx.checkTrue(!fileExists(out), label + ": no file written");
    return code;
}

// K5: the five LINKER_ERROR_* codes, with separately compiled modules
void testK5_LinkerErrors(TestContext& ctx) {
    const Linker::Unit half = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    const Linker::Unit minr = compile(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    const Linker::Unit p1 = compile(ctx, readFixture(ctx, "examples/prog1_geometry.citu"), "prog1_geometry");
    const Linker::Unit lib = compile(ctx, readFixture(ctx, "tests/fixtures/multi_lib.citu"), "multi_lib");
    const Linker::Unit app = compile(ctx, readFixture(ctx, "tests/fixtures/multi_app.citu"), "multi_app", {lib.symPath});
    ctx.checkEqual(expectFail(ctx, {half}, "K5_missing_main"), std::string("LINKER_ERROR_MISSING_MAIN"),
                   "K5: a library module alone has no main");
    ctx.checkEqual(expectFail(ctx, {minr, p1}, "K5_multiple_main"), std::string("LINKER_ERROR_MULTIPLE_MAIN"),
                   "K5: two separately compiled programs both define main");
    const Linker::Unit dupA = compile(ctx, "fn int32 helper ( ) shro\n    wapis 1\nkhtm\n"
                                           "fn int32 main ( ) shro\n    wapis helper ( )\nkhtm\n", "dup_a");
    const Linker::Unit dupB = compile(ctx, "fn int32 helper ( ) shro\n    wapis 2\nkhtm\n", "dup_b");
    ctx.checkEqual(expectFail(ctx, {dupA, dupB}, "K5_duplicate_function"), std::string("LINKER_ERROR_DUPLICATE_DEFINITION"),
                   "K5: helper defined by two modules");
    const Linker::Unit sA = compile(ctx, "struct S shro\n    int32 v\nkhtm\nfn int32 main ( ) shro\n    wapis 0\nkhtm\n", "struct_a");
    const Linker::Unit sB = compile(ctx, "struct S shro\n    int32 v\nkhtm\nfn int32 f ( ) shro\n    wapis 0\nkhtm\n", "struct_b");
    ctx.checkEqual(expectFail(ctx, {sA, sB}, "K5_duplicate_struct"), std::string("LINKER_ERROR_DUPLICATE_DEFINITION"),
                   "K5: struct S defined by two modules");
    ctx.checkEqual(expectFail(ctx, {app}, "K5_unresolved"), std::string("LINKER_ERROR_UNRESOLVED_EXTERNAL"),
                   "K5: multi_app without multi_lib");
    // multi_lib changed after multi_app was compiled against it
    const Linker::Unit libFn = compile(ctx, "struct Point shro\n    int32 x\n    int32 y\nkhtm\n"
                                            "fn int32 manhattan ( int32 a ) shro\n    wapis a\nkhtm\n", "lib_v2_fn");
    ctx.checkEqual(expectFail(ctx, {libFn, app}, "K5_function_signature"), std::string("LINKER_ERROR_SIGNATURE_MISMATCH"),
                   "K5: manhattan now takes one parameter");
    const Linker::Unit libSt = compile(ctx, "struct Point shro\n    int32 x\n    int16 y\nkhtm\n"
                                            "fn int32 manhattan ( int32 a , int32 b ) shro\n    wapis a + b\nkhtm\n", "lib_v2_struct");
    ctx.checkEqual(expectFail(ctx, {libSt, app}, "K5_struct_signature"), std::string("LINKER_ERROR_SIGNATURE_MISMATCH"),
                   "K5: Point.y changed type");
    // Reader-level failures
    ctx.checkEqual(expectFail(ctx, {Linker::Unit{kDir + "/absent.opt2.asm", minr.symPath}}, "K5_missing_file"),
                   std::string(""), "K5: missing file is an OS error");
    ctx.checkEqual(expectFail(ctx, {Linker::Unit{kDir + "/min_return.cg2.asm", minr.symPath}}, "K5_wrong_stage"), kInv,
                   "K5: a .cg2.asm is not Linker input");
    ctx.checkEqual(expectFail(ctx, {Linker::Unit{minr.opt2Path, half.symPath}}, "K5_mismatched_sym"), kInv,
                   "K5: .opt2.asm and .sym of different modules");
    ctx.checkEqual(expectFail(ctx, {}, "K5_no_module"), std::string(""), "K5: nothing to link");
}

// K6: instance reuse, and the harness catches a broken _start
void testK6_ReuseAndMutation(TestContext& ctx) {
    const Linker::Unit minr = compile(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    const Linker::Unit p3 = compile(ctx, readFixture(ctx, "examples/prog3_grades.citu"), "prog3_grades");
    const Linker::Unit half = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    Linker l;
    ctx.checkTrue(l.link({p3}), "K6: first link");
    ctx.checkTrue(!l.link({half}), "K6: failing link");
    ctx.checkTrue(l.getModule().records.empty(), "K6: failure clears the module");
    ctx.checkTrue(!l.writeLinked(kDir + "/never.linked.asm"), "K6: no write after a failure");
    ctx.checkTrue(l.link({minr}), "K6: recovery link (" + l.getErrorMessage() + ")");
    ctx.checkTrue(!l.hasError() && l.getErrorCode().empty() && l.getErrorMessage().empty(), "K6: error state reset");
    ctx.checkTrue(!l.writeLinked(kDir + "/no_such_dir/x.linked.asm"), "K6: missing directory fails");
    ctx.checkEqual(l.getErrorCode(), std::string(""), "K6: OS write failure has empty code");
    ctx.checkTrue(l.writeLinked(kDir + "/reuse.linked.asm"), "K6: write after recovery");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(kDir + "/reuse.linked.asm", produced) &&
                  loadFileBinary("tests/golden/min_return.linked.asm", golden) && produced == stripCR(golden),
                  "K6: reused instance reproduces the golden byte-for-byte");
    Linker fresh;
    ctx.checkTrue(!fresh.writeLinked(kDir + "/never.linked.asm"), "K6: writeLinked without link refused");
    // A _start that forgets to pass eax as the exit code is caught
    Linker lp3;
    ctx.checkTrue(lp3.link({p3}), "K6: link prog3");
    AsmModule broken = lp3.getModule();
    std::vector<AsmRecord> kept;
    for (const AsmRecord& r : broken.records) {
        if (!(r.field1 == "push" && r.field2 == "eax" && r.astNodeId == -1)) kept.push_back(r);
    }
    broken.records = kept;
    const asmemu::Result good = runStart(lp3.getModule());
    const asmemu::Result bad = runStart(broken);
    ctx.checkTrue(good.ok && good.eax == 143u && (!bad.ok || bad.eax != 143u),
                  "K6: a _start without push eax does not exit with 143 (" + bad.error + ")");
}

} // namespace

int main() {
    ICC_LK_MKDIR("build");
    ICC_LK_MKDIR(kDir.c_str());
    return runSuite("ICC Phase 8 Linker Test Suite", {
        {"K1_Min_Return_Linked_Golden_Byte_For_Byte", testK1_Golden},
        {"K2_Multi_File_Merge_And_Start", testK2_MultiFile},
        {"K3_Branch_Label_Collision_Prefixes", testK3_LabelCollision},
        {"K4_All_Programs_Exit_Codes", testK4_AllPrograms},
        {"K5_Linker_Error_Codes", testK5_LinkerErrors},
        {"K6_Reuse_And_Broken_Start", testK6_ReuseAndMutation}
    });
}
