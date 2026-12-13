// Phase 2 + Phase 3 + Phase 4 (Stages 4B and 4C) + Phases 5, 6 and 7 integration verifier.
// Option A pipeline: .ir -> Optimizer 1 -> .opt1.ir -> CodeGen 1 -> .cg1.asm -> CodeGen 2 -> .cg2.asm.
//
// Usage: test_integration <dir-with-icc-output>
//
// Expects that `icc -d <dir>` has already been run (one invocation per program)
// on examples/prog1..3 and tests/fixtures/{min_return,computeHalf,audit_module}.citu,
// and once on the two-file program tests/fixtures/multi_lib.citu + multi_app.citu.
// This program inspects the files the CLI actually wrote: it re-reads every .lex
// with LexReader, every .ast with AstReader, every .sym with SymReader (enforcing
// NODE_TYPES == @TOTAL_NODES), every .ir with IrReader (against that .sym and
// .ast) and every .cg1.asm / .cg2.asm with AsmReader (against the .ast node
// count), checks the Section 2 counts, compares the spec's golden files
// (Sections 5.2-5.6) byte-for-byte, checks that every .cg2.asm frame equals its
// prologue, and cross-checks the CLI output against independent Lexer/Parser,
// SemanticAnalyzer, IrBuilder, CodeGen1 and CodeGen2 runs.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "ast.h"
#include "ast_reader.h"
#include "ir.h"
#include "ir_builder.h"
#include "ir_reader.h"
#include "optimizer1.h"
#include "optimizer2.h"
#include "ir_schema.h"
#include "asm.h"
#include "asm_emulator.h"
#include "asm_reader.h"
#include "asm_schema.h"
#include "codegen1.h"
#include "codegen2.h"
#include "lex_reader.h"
#include "lexer.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym.h"
#include "sym_reader.h"
#include "token.h"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::cout << "  [FAIL] " << what << "\n";
    }
}

template <typename A, typename B>
void checkEq(const A& actual, const B& expected, const std::string& what) {
    ++g_checks;
    if (!(actual == expected)) {
        ++g_failures;
        std::cout << "  [FAIL] " << what << ": expected [" << expected << "], actual [" << actual << "]\n";
    }
}

bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

std::string stripCR(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c != '\r') {
            out.push_back(c);
        }
    }
    return out;
}

struct Sample {
    std::string citu;
    std::string stem;
    std::size_t tokens;
    std::size_t nodes;
    std::vector<std::string> topLevel;  // "STRUCT_DEF:Box", "FUNC_DEF:calcArea", ...
    std::size_t structs, funcs, scopes, symbols;  // expected .sym section sizes
    std::size_t irInstrs;                         // expected @TOTAL_IR_INSTRS
};

// The .ir written by the CLI: IrReader with the module's .sym and .ast node count,
// LF only, no leftover .ir.tmp, and identical to an independent IrBuilder run.
// Returns the instructions read from disk.
std::vector<IRInstruction> verifyIr(const std::string& outDir, const std::string& stem, const SymbolTable& symbols,
                                    int totalNodes) {
    const std::string irPath = outDir + "/" + stem + ".ir";
    ir_schema::Context c;
    c.symbols = &symbols;
    c.totalAstNodes = totalNodes;
    IrReader ir;
    check(ir.read(irPath, c), "IrReader accepts " + irPath + " with its .sym and @TOTAL_NODES " +
                              std::to_string(totalNodes) + " (" + ir.getErrorMessage() + ")");
    checkEq(ir.getFormatTag(), std::string("ICC_IR"), stem + ": .ir tag");
    checkEq(ir.getSourceFilename(), stem + ".citu", stem + ": .ir @SOURCE");
    std::string rawIr;
    check(readFile(irPath, rawIr) && rawIr.find('\r') == std::string::npos, stem + ": .ir uses LF line endings");
    std::string leftover;
    check(!readFile(irPath + ".tmp", leftover), stem + ": no leftover .ir.tmp");

    IrBuilder builder;
    const std::string refIr = outDir + "/" + stem + ".ref.ir";
    check(builder.build(outDir + "/" + stem + ".ast", outDir + "/" + stem + ".sym") && builder.writeIr(refIr),
          stem + ": independent IR build (" + builder.getErrorMessage() + ")");
    std::string refText;
    check(readFile(refIr, refText) && refText == rawIr, stem + ": CLI .ir equals independent IrBuilder run");
    std::remove(refIr.c_str());
    return ir.getInstructions();
}

// The .cg1.asm written by the CLI: AsmReader with the .ast node count, LF only,
// no leftover .cg1.asm.tmp, and identical to an independent CodeGen1 run.
// Returns the module read from disk.
// The .opt1.ir written by the CLI: IrReader (tag ICC_OPT1_IR) with the module's .sym
// and .ast node count, LF only, no leftover .opt1.ir.tmp, never longer than the .ir,
// and identical to an independent Optimizer1 run on the CLI's .ir and .sym.
std::vector<IRInstruction> verifyOpt1(const std::string& outDir, const std::string& stem, const SymbolTable& symbols,
                                      int totalNodes, std::size_t irSize) {
    const std::string path = outDir + "/" + stem + ".opt1.ir";
    ir_schema::Context c;
    c.symbols = &symbols;
    c.totalAstNodes = totalNodes;
    IrReader reader;
    check(reader.read(path, c), "IrReader accepts " + path + " (" + reader.getErrorMessage() + ")");
    checkEq(reader.getFormatTag(), std::string("ICC_OPT1_IR"), stem + ": .opt1.ir tag");
    checkEq(reader.getSourceFilename(), stem + ".citu", stem + ": .opt1.ir @SOURCE");
    check(reader.getInstructions().size() <= irSize, stem + ": .opt1.ir is never longer than the .ir");
    std::string raw;
    check(readFile(path, raw) && raw.find('\r') == std::string::npos, stem + ": .opt1.ir uses LF line endings");
    std::string leftover;
    check(!readFile(path + ".tmp", leftover), stem + ": no leftover .opt1.ir.tmp");
    Optimizer1 optimizer;
    const std::string ref = outDir + "/" + stem + ".ref.opt1.ir";
    check(optimizer.optimize(outDir + "/" + stem + ".ir", outDir + "/" + stem + ".sym") && optimizer.writeOpt1(ref),
          stem + ": independent Optimizer 1 run (" + optimizer.getErrorMessage() + ")");
    std::string refText;
    check(readFile(ref, refText) && refText == raw, stem + ": CLI .opt1.ir equals independent Optimizer1 run");
    std::remove(ref.c_str());
    return reader.getInstructions();
}

AsmModule verifyCg1(const std::string& outDir, const std::string& stem, int totalNodes) {
    const std::string asmPath = outDir + "/" + stem + ".cg1.asm";
    asm_schema::Context c;
    c.totalAstNodes = totalNodes;
    AsmReader reader;
    check(reader.read(asmPath, c), "AsmReader accepts " + asmPath + " with @TOTAL_NODES " + std::to_string(totalNodes) +
                                   " (" + reader.getErrorMessage() + ")");
    checkEq(reader.getModule().format, std::string("ICC_CG1_ASM"), stem + ": .cg1.asm tag");
    checkEq(reader.getModule().source, stem + ".citu", stem + ": .cg1.asm @SOURCE");
    std::string rawAsm;
    check(readFile(asmPath, rawAsm) && rawAsm.find('\r') == std::string::npos, stem + ": .cg1.asm uses LF line endings");
    std::string leftover;
    check(!readFile(asmPath + ".tmp", leftover), stem + ": no leftover .cg1.asm.tmp");

    CodeGen1 codegen;
    const std::string refAsm = outDir + "/" + stem + ".ref.cg1.asm";
    check(codegen.generate(outDir + "/" + stem + ".opt1.ir", outDir + "/" + stem + ".sym") && codegen.writeAsm(refAsm),
          stem + ": independent CodeGen 1 run (" + codegen.getErrorMessage() + ")");
    std::string refText;
    check(readFile(refAsm, refText) && refText == rawAsm, stem + ": CLI .cg1.asm equals independent CodeGen1 run");
    std::remove(refAsm.c_str());
    return reader.getModule();
}

// The .cg2.asm written by the CLI: AsmReader with the .ast node count, LF only, no
// leftover .cg2.asm.tmp, identical to an independent CodeGen2 run on the CLI's
// .cg1.asm, and every function's @MEM_FUNC equal to its prologue `sub esp, N`.
// The .opt2.asm written by the CLI (Phase 7): AsmReader with the .ast node count, LF
// only, no leftover .opt2.asm.tmp, identical to an independent Optimizer2 run on the
// CLI's .cg2.asm, and with the .cg2.asm memory map (frames, symbols, temporaries)
// carried over unchanged.
AsmModule verifyOpt2(const std::string& outDir, const std::string& stem, int totalNodes, const AsmModule& cg2) {
    const std::string asmPath = outDir + "/" + stem + ".opt2.asm";
    asm_schema::Context c;
    c.totalAstNodes = totalNodes;
    AsmReader reader;
    check(reader.read(asmPath, c), "AsmReader accepts " + asmPath + " (" + reader.getErrorMessage() + ")");
    const AsmModule& m = reader.getModule();
    checkEq(m.format, std::string("ICC_OPT2_ASM"), stem + ": .opt2.asm tag");
    checkEq(m.source, stem + ".citu", stem + ": .opt2.asm @SOURCE");
    std::string raw;
    check(readFile(asmPath, raw) && raw.find('\r') == std::string::npos, stem + ": .opt2.asm uses LF line endings");
    std::string leftover;
    check(!readFile(asmPath + ".tmp", leftover), stem + ": no leftover .opt2.asm.tmp");
    Optimizer2 optimizer;
    const std::string ref = outDir + "/" + stem + ".ref.opt2.asm";
    check(optimizer.optimize(outDir + "/" + stem + ".cg2.asm") && optimizer.writeAsm(ref),
          stem + ": independent Optimizer 2 run (" + optimizer.getErrorMessage() + ")");
    std::string refText;
    check(readFile(ref, refText) && refText == raw, stem + ": CLI .opt2.asm equals independent Optimizer2 run");
    std::remove(ref.c_str());
    checkEq(m.memFuncs.size(), cg2.memFuncs.size(), stem + ": .opt2.asm keeps every @MEM_FUNC");
    for (std::size_t i = 0; i < m.memFuncs.size() && i < cg2.memFuncs.size(); ++i) {
        checkEq(m.memFuncs[i].stackFrameBytes, cg2.memFuncs[i].stackFrameBytes,
                stem + ": frame of " + m.memFuncs[i].funcName + " unchanged by Optimizer 2");
    }
    checkEq(m.memSyms.size(), cg2.memSyms.size(), stem + ": .opt2.asm keeps every @MEM_SYM");
    checkEq(m.memTemps.size(), cg2.memTemps.size(), stem + ": .opt2.asm copies every @MEM_TEMP");
    return m;
}

AsmModule verifyCg2(const std::string& outDir, const std::string& stem, int totalNodes, const AsmModule& cg1) {
    const std::string asmPath = outDir + "/" + stem + ".cg2.asm";
    asm_schema::Context c;
    c.totalAstNodes = totalNodes;
    AsmReader reader;
    check(reader.read(asmPath, c), "AsmReader accepts " + asmPath + " with @TOTAL_NODES " + std::to_string(totalNodes) +
                                   " (" + reader.getErrorMessage() + ")");
    const AsmModule& m = reader.getModule();
    checkEq(m.format, std::string("ICC_CG2_ASM"), stem + ": .cg2.asm tag");
    checkEq(m.source, stem + ".citu", stem + ": .cg2.asm @SOURCE");
    std::string rawAsm;
    check(readFile(asmPath, rawAsm) && rawAsm.find('\r') == std::string::npos, stem + ": .cg2.asm uses LF line endings");
    std::string leftover;
    check(!readFile(asmPath + ".tmp", leftover), stem + ": no leftover .cg2.asm.tmp");

    CodeGen2 codegen;
    const std::string refAsm = outDir + "/" + stem + ".ref.cg2.asm";
    check(codegen.generate(outDir + "/" + stem + ".cg1.asm") && codegen.writeAsm(refAsm),
          stem + ": independent CodeGen 2 run (" + codegen.getErrorMessage() + ")");
    std::string refText;
    check(readFile(refAsm, refText) && refText == rawAsm, stem + ": CLI .cg2.asm equals independent CodeGen2 run");
    std::remove(refAsm.c_str());

    checkEq(m.memFuncs.size(), cg1.memFuncs.size(), stem + ": .cg2.asm keeps every @MEM_FUNC");
    checkEq(m.memSyms.size(), cg1.memSyms.size(), stem + ": .cg2.asm keeps every @MEM_SYM");
    check(m.memTemps.size() <= cg1.memTemps.size(), stem + ": .cg2.asm never adds temporaries");
    check(m.records.size() <= cg1.records.size(), stem + ": .cg2.asm never adds records");
    std::string fn;
    std::map<std::string, int> sub;
    for (const AsmRecord& r : m.records) {
        if (r.recKind == "LBL" && r.field2 == "FUNC_ENTRY") {
            fn = r.field1;
        }
        if (r.recKind == "INS" && r.field1 == "sub" && r.field2 == "esp") {
            sub[fn] = std::stoi(r.field3);
        }
    }
    for (const MemFuncInfo& f : m.memFuncs) {
        checkEq(sub.count(f.funcName) ? sub[f.funcName] : 0, f.stackFrameBytes,
                stem + ": " + f.funcName + " @MEM_FUNC equals its prologue sub esp");
    }
    return m;
}

std::size_t countDirectives(const AsmModule& m, const std::string& kind) {
    std::size_t n = 0;
    for (const AsmRecord& r : m.records) {
        n += (r.recKind == "DIR" && r.field1 == kind) ? 1 : 0;
    }
    return n;
}

void verifySample(const std::string& outDir, const Sample& s) {
    std::cout << "--- " << s.citu << "\n";
    const int before = g_failures;
    const std::string lexPath = outDir + "/" + s.stem + ".lex";
    const std::string astPath = outDir + "/" + s.stem + ".ast";
    const std::string baseName = s.stem + ".citu";

    // 1. The .lex written by the CLI passes the full LexReader protocol
    LexReader lr;
    check(lr.read(lexPath), "LexReader accepts " + lexPath + " (" + lr.getErrorMessage() + ")");
    checkEq(lr.getTokens().size(), s.tokens, s.stem + ": token count (Spec Sec 2, incl. $)");
    checkEq(lr.getSourceFilename(), baseName, s.stem + ": .lex @SOURCE");

    // 2. The .ast written by the CLI passes the full AstReader protocol
    AstReader ar;
    check(ar.read(astPath), "AstReader accepts " + astPath + " (" + ar.getErrorMessage() + ")");
    const std::vector<ASTNode>& ast = ar.getAstNodes();
    checkEq(ast.size(), s.nodes, s.stem + ": AST node count (Spec Sec 2)");
    checkEq(ar.getSourceFilename(), baseName, s.stem + ": .ast @SOURCE");

    // 3. Top-level structure (PROG children, in order)
    if (!ast.empty()) {
        checkEq(ast[0].childIds.size(), s.topLevel.size(), s.stem + ": PROG child count");
        for (std::size_t i = 0; i < ast[0].childIds.size() && i < s.topLevel.size(); ++i) {
            const ASTNode& c = ast[static_cast<std::size_t>(ast[0].childIds[i])];
            checkEq(c.nodeKind + ":" + c.lexeme, s.topLevel[i], s.stem + ": PROG child " + std::to_string(i));
        }
    }

    // 4. Every .lex/.ast record and line ends with LF only
    std::string rawLex;
    std::string rawAst;
    check(readFile(lexPath, rawLex) && readFile(astPath, rawAst), s.stem + ": raw files readable");
    check(rawLex.find('\r') == std::string::npos && rawAst.find('\r') == std::string::npos,
          s.stem + ": intermediate files use LF line endings");
    check(rawLex.size() >= 10 && rawLex.compare(rawLex.size() - 10, 10, "@END_FILE\n") == 0,
          s.stem + ": .lex ends with @END_FILE");
    check(rawAst.size() >= 10 && rawAst.compare(rawAst.size() - 10, 10, "@END_FILE\n") == 0,
          s.stem + ": .ast ends with @END_FILE");

    // 5. Cross-check against an independent in-memory run of the same source
    std::string source;
    check(readFile(s.citu, source), s.stem + ": source readable");
    Lexer lexer(source, baseName);
    check(lexer.scanTokens(), s.stem + ": independent lex");
    const std::vector<Token>& ref = lexer.getTokens();
    checkEq(ref.size(), lr.getTokens().size(), s.stem + ": independent token count");
    for (std::size_t i = 0; i < ref.size() && i < lr.getTokens().size(); ++i) {
        const Token& a = lr.getTokens()[i];
        const Token& b = ref[i];
        if (a.index != b.index || a.line != b.line || a.col != b.col || a.terminal != b.terminal ||
            a.category != b.category || a.lexeme != b.lexeme || a.parsedIntVal != b.parsedIntVal) {
            check(false, s.stem + ": token " + std::to_string(i) + " differs between .lex and in-memory lex");
            break;
        }
    }
    Parser parser;
    check(parser.parseTokens(ref, baseName), s.stem + ": independent parse");
    const std::vector<ASTNode>& refAst = parser.getAstNodes();
    checkEq(refAst.size(), ast.size(), s.stem + ": independent AST node count");
    for (std::size_t i = 0; i < refAst.size() && i < ast.size(); ++i) {
        const ASTNode& a = ast[i];
        const ASTNode& b = refAst[i];
        if (a.nodeId != b.nodeId || a.parentId != b.parentId || a.childIndex != b.childIndex ||
            a.nodeKind != b.nodeKind || a.astOp != b.astOp || a.lexeme != b.lexeme ||
            a.litVal != b.litVal || a.line != b.line || a.childIds != b.childIds) {
            check(false, s.stem + ": AST node " + std::to_string(i) + " differs between .ast and in-memory parse");
            break;
        }
    }

    // 6. The .sym written by the CLI passes the full SymReader protocol, including Rule 5
    const std::string symPath = outDir + "/" + s.stem + ".sym";
    SymReader sr;
    check(sr.read(symPath, static_cast<int>(ast.size())),
          "SymReader accepts " + symPath + " with @TOTAL_NODES " + std::to_string(ast.size()) +
          " (" + sr.getErrorMessage() + ")");
    const SymbolTable& t = sr.getSymbolTable();
    checkEq(sr.getSourceFilename(), baseName, s.stem + ": .sym @SOURCE");
    checkEq(t.nodeTypes.size(), ast.size(), s.stem + ": NODE_TYPES == @TOTAL_NODES");
    checkEq(t.structs.size(), s.structs, s.stem + ": .sym STRUCTS");
    checkEq(t.functions.size(), s.funcs, s.stem + ": .sym FUNCS");
    checkEq(t.scopes.size(), s.scopes, s.stem + ": .sym SCOPES");
    checkEq(t.symbols.size(), s.symbols, s.stem + ": .sym SYMBOLS");
    for (const FunctionInfo& f : t.functions) {
        check(!f.isExternal && f.sourceFile == baseName, s.stem + ": function " + f.funcName + " is a local definition");
    }
    std::string rawSym;
    check(readFile(symPath, rawSym) && rawSym.find('\r') == std::string::npos, s.stem + ": .sym uses LF line endings");
    std::string leftover;
    check(!readFile(symPath + ".tmp", leftover), s.stem + ": no leftover .sym.tmp");

    // 7. Cross-check: an independent SemanticAnalyzer run on the CLI's .ast/.lex reproduces the .sym
    SemanticAnalyzer sa;
    const std::string refSym = outDir + "/" + s.stem + ".ref.sym";
    check(sa.analyze(astPath, lexPath) && sa.writeSym(refSym),
          s.stem + ": independent analysis (" + sa.getErrorMessage() + ")");
    std::string refText;
    check(readFile(refSym, refText) && refText == rawSym, s.stem + ": CLI .sym equals independent analysis");
    std::remove(refSym.c_str());

    // 8. The .ir written by the CLI (Stage 4B)
    const std::vector<IRInstruction> ir = verifyIr(outDir, s.stem, t, static_cast<int>(ast.size()));
    checkEq(ir.size(), s.irInstrs, s.stem + ": @TOTAL_IR_INSTRS");
    std::size_t funcBlocks = 0;
    for (const IRInstruction& in : ir) {
        funcBlocks += (in.opcode == "FUNC_BEGIN") ? 1 : 0;
    }
    checkEq(funcBlocks, s.funcs, s.stem + ": one FUNC_BEGIN ... FUNC_END block per local function");

    // 8b. The .opt1.ir written by the CLI (Phase 6), which CodeGen 1 lowers (Option A)
    const std::vector<IRInstruction> opt1 = verifyOpt1(outDir, s.stem, t, static_cast<int>(ast.size()), ir.size());

    // 9. The .cg1.asm written by the CLI (Stage 4C)
    const AsmModule cg1 = verifyCg1(outDir, s.stem, static_cast<int>(ast.size()));
    checkEq(cg1.memFuncs.size(), s.funcs, s.stem + ": one @MEM_FUNC per local function");
    checkEq(countDirectives(cg1, "GLOBAL"), s.funcs, s.stem + ": one GLOBAL per local function");
    checkEq(countDirectives(cg1, "EXTERN"), static_cast<std::size_t>(0), s.stem + ": no EXTERN in a one-file program");
    checkEq(cg1.memSyms.size(), t.symbols.size(), s.stem + ": one @MEM_SYM per .sym symbol");
    checkEq(cg1.memStructs.size(), t.structs.size(), s.stem + ": one @MEM_STRUCT per .sym struct");

    // 10. The .cg2.asm written by the CLI (Phase 5)
    const AsmModule cg2 = verifyCg2(outDir, s.stem, static_cast<int>(ast.size()), cg1);

    // 11. The .opt2.asm written by the CLI (Phase 7)
    const AsmModule opt2 = verifyOpt2(outDir, s.stem, static_cast<int>(ast.size()), cg2);

    std::cout << ((g_failures == before) ? "  OK: " : "  ERRORS: ")
              << lr.getTokens().size() << " tokens, " << ast.size() << " AST nodes, "
              << t.symbols.size() << " symbols, " << t.scopes.size() << " scopes, "
              << ir.size() << " IR instructions, " << opt1.size() << " optimized, " << cg1.records.size()
              << " .cg1.asm records, "
              << cg2.records.size() << " .cg2.asm records, " << cg2.memTemps.size() << " retained temporaries, "
              << opt2.records.size() << " .opt2.asm records\n";
}

// Two-file program compiled by one icc invocation: multi_app imports multi_lib.sym
void verifyMultiFile(const std::string& outDir) {
    std::cout << "--- multi-file: tests/fixtures/multi_lib.citu + multi_app.citu\n";
    const int before = g_failures;
    AstReader ar;
    check(ar.read(outDir + "/multi_app.ast"), "multi_app.ast readable");
    SymReader lib;
    SymReader app;
    check(lib.read(outDir + "/multi_lib.sym"), "multi_lib.sym readable (" + lib.getErrorMessage() + ")");
    check(app.read(outDir + "/multi_app.sym", static_cast<int>(ar.getAstNodes().size())),
          "multi_app.sym readable (" + app.getErrorMessage() + ")");
    const SymbolTable& l = lib.getSymbolTable();
    const SymbolTable& t = app.getSymbolTable();
    checkEq(l.functions.size(), static_cast<std::size_t>(1), "multi_lib: 1 function");
    checkEq(t.structs.size(), static_cast<std::size_t>(1), "multi_app: 1 imported struct");
    checkEq(t.functions.size(), static_cast<std::size_t>(2), "multi_app: imported manhattan + local main");
    if (t.structs.size() == 1 && t.functions.size() == 2) {
        check(t.structs[0].structName == "Point" && t.structs[0].isExternal &&
              t.structs[0].sourceFile == "multi_lib.citu", "multi_app: Point is IS_EXTERNAL=1 from multi_lib.citu");
        check(t.functions[0].funcName == "manhattan" && t.functions[0].isExternal &&
              t.functions[0].sourceFile == "multi_lib.citu" && t.functions[0].params.size() == 2,
              "multi_app: manhattan is IS_EXTERNAL=1 from multi_lib.citu with 2 params");
        check(t.functions[1].funcName == "main" && !t.functions[1].isExternal, "multi_app: main is local");
    }
    bool callResolved = false;
    for (std::size_t i = 0; i < ar.getAstNodes().size() && i < t.nodeTypes.size(); ++i) {
        const ASTNode& n = ar.getAstNodes()[i];
        if (n.nodeKind == "FUNC_CALL_EXPR" && n.lexeme == "manhattan") {
            callResolved = t.nodeTypes[i].refKind == "FUNC_REF" && t.nodeTypes[i].resolvedId == 0;
        }
    }
    check(callResolved, "multi_app: call to manhattan resolves to imported FUNC_ID 0");

    // Each unit emits its own .ir; multi_app calls the external manhattan and uses
    // the imported struct Point through its file-local STRUCT_ID 0
    AstReader libAst;
    check(libAst.read(outDir + "/multi_lib.ast"), "multi_lib.ast readable");
    SymReader libFull;
    check(libFull.read(outDir + "/multi_lib.sym", static_cast<int>(libAst.getAstNodes().size())),
          "multi_lib.sym readable with @TOTAL_NODES");
    const std::vector<IRInstruction> libIr =
        verifyIr(outDir, "multi_lib", libFull.getSymbolTable(), static_cast<int>(libAst.getAstNodes().size()));
    const std::vector<IRInstruction> appIr = verifyIr(outDir, "multi_app", t, static_cast<int>(ar.getAstNodes().size()));
    checkEq(libIr.size(), static_cast<std::size_t>(4), "multi_lib: 4 IR instructions");
    checkEq(appIr.size(), static_cast<std::size_t>(10), "multi_app: 10 IR instructions");
    bool externalCall = false;
    bool importedField = false;
    bool definesManhattan = false;
    for (const IRInstruction& in : appIr) {
        externalCall = externalCall || (in.opcode == "CALL" && in.arg1 == "fn:manhattan" && in.arg2 == "argc:2");
        importedField = importedField || (in.opcode == "FIELD_STORE" && in.arg1 == "field:0:Point:0:x");
        definesManhattan = definesManhattan || (in.opcode == "FUNC_BEGIN" && in.dest == "fn:manhattan");
    }
    check(externalCall, "multi_app.ir: CALL fn:manhattan argc:2 (external function)");
    check(importedField, "multi_app.ir: FIELD_STORE through imported struct Point");
    check(!definesManhattan, "multi_app.ir: the imported function has no FUNC_BEGIN block");

    // Each unit emits its own .cg1.asm: multi_lib exports manhattan, multi_app
    // declares it EXTERN and calls it, and lays out the imported struct Point
    verifyOpt1(outDir, "multi_lib", libFull.getSymbolTable(), static_cast<int>(libAst.getAstNodes().size()), libIr.size());
    verifyOpt1(outDir, "multi_app", t, static_cast<int>(ar.getAstNodes().size()), appIr.size());
    const AsmModule libAsm = verifyCg1(outDir, "multi_lib", static_cast<int>(libAst.getAstNodes().size()));
    const AsmModule appAsm = verifyCg1(outDir, "multi_app", static_cast<int>(ar.getAstNodes().size()));
    checkEq(countDirectives(libAsm, "GLOBAL"), static_cast<std::size_t>(1), "multi_lib.cg1.asm: GLOBAL manhattan");
    checkEq(countDirectives(libAsm, "EXTERN"), static_cast<std::size_t>(0), "multi_lib.cg1.asm: no EXTERN");
    bool externManhattan = false;
    bool callManhattan = false;
    for (const AsmRecord& r : appAsm.records) {
        externManhattan = externManhattan || (r.recKind == "DIR" && r.field1 == "EXTERN" && r.field2 == "manhattan");
        callManhattan = callManhattan || (r.recKind == "INS" && r.nasmText == "call manhattan");
    }
    check(externManhattan, "multi_app.cg1.asm: extern manhattan");
    check(callManhattan, "multi_app.cg1.asm: call manhattan");
    check(appAsm.memStructs.size() == 1 && appAsm.memStructs[0].structName == "Point" &&
          appAsm.memStructs[0].fieldLayout == "x:0:4,y:4:4", "multi_app.cg1.asm: @MEM_STRUCT of the imported Point");
    const AsmModule libCg2 = verifyCg2(outDir, "multi_lib", static_cast<int>(libAst.getAstNodes().size()), libAsm);
    const AsmModule appCg2 = verifyCg2(outDir, "multi_app", static_cast<int>(ar.getAstNodes().size()), appAsm);
    bool externKept = false;
    for (const AsmRecord& r : appCg2.records) {
        externKept = externKept || (r.recKind == "DIR" && r.field1 == "EXTERN" && r.field2 == "manhattan");
    }
    check(externKept, "multi_app.cg2.asm: extern manhattan kept");
    checkEq(libCg2.memTemps.size(), static_cast<std::size_t>(0), "multi_lib.cg2.asm: no retained temporary");
    checkEq(appCg2.memTemps.size(), static_cast<std::size_t>(1), "multi_app.cg2.asm: the first manhattan argument is retained");
    verifyOpt2(outDir, "multi_lib", static_cast<int>(libAst.getAstNodes().size()), libCg2);
    const AsmModule appOpt2 = verifyOpt2(outDir, "multi_app", static_cast<int>(ar.getAstNodes().size()), appCg2);
    bool externInOpt2 = false;
    for (const AsmRecord& r : appOpt2.records) {
        externInOpt2 = externInOpt2 || (r.recKind == "DIR" && r.field1 == "EXTERN" && r.field2 == "manhattan");
    }
    check(externInOpt2, "multi_app.opt2.asm: extern manhattan kept");
    std::cout << ((g_failures == before) ? "  OK" : "  ERRORS") << "\n";
}

void verifyGolden(const std::string& produced, const std::string& golden) {
    std::string a;
    std::string b;
    const bool okA = readFile(produced, a);
    const bool okB = readFile(golden, b);
    check(okA, "read " + produced);
    check(okB, "read " + golden);
    // Golden files are copied from the spec text; tolerate CRLF checkouts of them.
    const bool same = okA && okB && a == stripCR(b);
    check(same, produced + " is byte-identical to " + golden);
    std::cout << "--- golden " << golden << ": " << (same ? "OK" : "MISMATCH") << "\n";
}

// Phase 8: <name>.linked.asm written by `icc --stop-after link`, re-read through
// AsmReader (full Section 5.6-C validation), executed from _start by the emulator and
// compared with the modules' own .opt2.asm
void verifyLinked(const std::string& outDir, const std::string& name, const std::vector<std::string>& stems,
                  uint32_t exitCode) {
    const std::string path = outDir + "/" + name + ".linked.asm";
    AsmReader reader;
    const bool ok = reader.read(path);
    check(ok, "AsmReader accepts " + path + " (" + reader.getErrorMessage() + ")");
    if (!ok) {
        return;
    }
    const AsmModule& linked = reader.getModule();
    checkEq(linked.format, std::string("ICC_LINKED_ASM"), path + ": tag");
    std::string sources;
    std::vector<AsmModule> mods;
    for (const std::string& stem : stems) {
        AsmReader r;
        check(r.read(outDir + "/" + stem + ".opt2.asm"), "AsmReader accepts " + stem + ".opt2.asm");
        mods.push_back(r.getModule());
        sources += (sources.empty() ? "" : ",") + r.getModule().source;
    }
    checkEq(linked.source, sources, path + ": @SOURCE lists every module in order");
    std::size_t ins = 0;
    std::size_t temps = 0;
    for (const AsmModule& m : mods) {
        for (const AsmRecord& r : m.records) ins += (r.recKind == "INS") ? 1 : 0;
        temps += m.memTemps.size();
    }
    std::size_t linkedIns = 0;
    for (const AsmRecord& r : linked.records) {
        linkedIns += (r.recKind == "INS") ? 1 : 0;
        if (r.recKind == "LBL" && r.field2 == "BRANCH_TARGET") {
            check(r.field1.size() > 3 && r.field1[0] == 'M', path + ": branch label " + r.field1 + " is module-prefixed");
        }
    }
    checkEq(linkedIns, ins + 3, path + ": every module instruction kept, plus the 3 of _start");
    checkEq(linked.memTemps.size(), temps, path + ": @MEM_TEMP lines copied");
    std::vector<std::string> head;
    for (std::size_t i = 0; i < 3 && i < linked.records.size(); ++i) head.push_back(linked.records[i].nasmText);
    check(head == (std::vector<std::string>{"section .text", "extern _ExitProcess@4", "global _start"}),
          path + ": header starts section / extern _ExitProcess@4 / global _start");
    asmemu::Machine run({&linked});
    const asmemu::Result r = run.call("_start", {});
    check(r.ok && r.exited, path + ": _start runs to _ExitProcess@4 (" + r.error + ")");
    checkEq(r.eax, exitCode, path + ": process exit code");
    std::vector<const AsmModule*> ptrs;
    for (const AsmModule& m : mods) ptrs.push_back(&m);
    asmemu::Machine unlinked(ptrs);
    asmemu::Machine merged({&linked});
    const asmemu::Result a = unlinked.call("main", {});
    const asmemu::Result b = merged.call("main", {});
    check(a.ok && b.ok && a.eax == b.eax && a.steps == b.steps && a.memOps == b.memOps,
          path + ": linked main runs exactly like the .opt2.asm main");
    std::cout << "--- linked " << name << ".linked.asm: " << linked.records.size() << " records, _start exit code "
              << r.eax << "\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: test_integration <dir-with-icc-output>\n";
        return 2;
    }
    const std::string outDir = argv[1];
    std::cout << "=== ICC Phase 2-8 Integration Verification (CLI output in '" << outDir << "') ===\n";

    const std::vector<Sample> samples = {
        {"examples/prog1_geometry.citu", "prog1_geometry", 122, 84,
         {"STRUCT_DEF:Box", "FUNC_DEF:calcArea", "FUNC_DEF:scaleBox", "FUNC_DEF:main"}, 1, 3, 6, 9, 37},
        {"examples/prog2_payroll.citu", "prog2_payroll", 141, 104,
         {"STRUCT_DEF:Employee", "FUNC_DEF:computeBonus", "FUNC_DEF:main"}, 1, 2, 7, 7, 44},
        {"examples/prog3_grades.citu", "prog3_grades", 144, 107,
         {"STRUCT_DEF:Student", "FUNC_DEF:evaluateGrade", "FUNC_DEF:auditRecord", "FUNC_DEF:main"}, 1, 3, 9, 7, 46},
        {"tests/fixtures/min_return.citu", "min_return", 10, 7, {"FUNC_DEF:main"}, 0, 1, 1, 0, 3},
        {"tests/fixtures/computeHalf.citu", "computeHalf", 19, 14, {"FUNC_DEF:computeHalf"}, 0, 1, 1, 2, 5},
        {"tests/fixtures/audit_module.citu", "audit_module", 27, 21, {"FUNC_DEF:auditRecord"}, 0, 1, 2, 2, 8}
    };
    for (const Sample& s : samples) {
        verifySample(outDir, s);
    }

    verifyGolden(outDir + "/min_return.lex", "tests/golden/min_return.lex");
    verifyGolden(outDir + "/min_return.ast", "tests/golden/min_return.ast");
    verifyGolden(outDir + "/computeHalf.ast", "tests/golden/computeHalf.ast");
    verifyGolden(outDir + "/min_return.sym", "tests/golden/min_return.sym");
    verifyGolden(outDir + "/computeHalf.ir", "tests/golden/computeHalf.ir");
    verifyGolden(outDir + "/audit_module.ir", "tests/golden/audit_module.ir");
    verifyGolden(outDir + "/audit_module.opt1.ir", "tests/golden/audit_module.opt1.ir");
    verifyGolden(outDir + "/computeHalf.cg1.asm", "tests/golden/computeHalf.cg1.asm");
    verifyGolden(outDir + "/computeHalf.cg2.asm", "tests/golden/computeHalf.cg2.asm");
    verifyGolden(outDir + "/computeHalf.opt2.asm", "tests/golden/computeHalf.opt2.asm");
    verifyMultiFile(outDir);

    verifyGolden(outDir + "/min_return.linked.asm", "tests/golden/min_return.linked.asm");
    verifyLinked(outDir, "min_return", {"min_return"}, 0);
    verifyLinked(outDir, "prog1_geometry", {"prog1_geometry"}, 100);
    verifyLinked(outDir, "prog2_payroll", {"prog2_payroll"}, 0);
    verifyLinked(outDir, "prog3_grades", {"prog3_grades"}, 143);
    verifyLinked(outDir, "multi", {"multi_lib", "multi_app"}, 7);

    std::cout << "\n=== Summary: " << (g_checks - g_failures) << " checks passed, "
              << g_failures << " failed, " << g_checks << " total ===\n";
    return (g_failures == 0) ? 0 : 1;
}
