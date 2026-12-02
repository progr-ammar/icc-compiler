// Phase 4 Stage 4B: IrBuilder test suite (Specification v1.4, Section 5.5; Decision C1 = Option A).
// Run from the repository root (reads examples/, tests/fixtures/ and tests/golden/,
// writes build/test_ir_builder/).
//
// Every module goes through the real file-decoupled pipeline:
//   source -> Lexer/LexWriter -> .lex -> Parser/AstWriter -> .ast
//          -> SemanticAnalyzer/SymWriter -> .sym -> IrBuilder (AstReader + SymReader)
//          -> IrWriter -> .ir -> IrReader (validated against the .sym and .ast)

#include <cstdio>
#include <string>
#include <vector>

#include "ast.h"
#include "ast_reader.h"
#include "ast_writer.h"
#include "ir.h"
#include "ir_builder.h"
#include "ir_reader.h"
#include "ir_schema.h"
#include "ir_test_support.h"
#include "lex_writer.h"
#include "lexer.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym_reader.h"
#include "sym_test_support.h"

using namespace symtest;
using namespace irtest;

namespace {

const std::string kDir = "build/test_ir_builder";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";

struct Unit {
    bool ok = false;
    std::string stem;
    std::string lex;
    std::string ast;
    std::string sym;
    std::string ir;
};

void ensureDir() {
    ICC_IR_MKDIR("build");
    ICC_IR_MKDIR(kDir.c_str());
}

std::string stripCR(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c != '\r') {
            out.push_back(c);
        }
    }
    return out;
}

// Phases 2-3 on disk: <stem>.lex, <stem>.ast, <stem>.sym (importing earlier .sym files)
Unit pipeline(TestContext& ctx, const std::string& source, const std::string& stem,
              const std::vector<std::string>& importSyms = {}) {
    ensureDir();
    Unit u;
    u.stem = stem;
    const std::string base = kDir + "/" + stem;
    u.lex = base + ".lex";
    u.ast = base + ".ast";
    u.sym = base + ".sym";
    u.ir = base + ".ir";
    const std::string name = stem + ".citu";
    Lexer lexer(source, name);
    LexWriter lw;
    Parser parser;
    AstWriter aw;
    SemanticAnalyzer sa;
    if (!lexer.scanTokens() || !lw.write(u.lex, name, lexer.getTokens()) || !parser.parseFromLexFile(u.lex) ||
        !aw.write(u.ast, parser.getSourceFilename(), parser.getAstNodes()) || !sa.analyze(u.ast, u.lex, importSyms) ||
        !sa.writeSym(u.sym)) {
        ctx.fail(stem + ": Phase 2-3 pipeline failed: " + lexer.getErrorMessage() + parser.getErrorMessage() +
                 sa.getErrorMessage());
        return u;
    }
    u.ok = true;
    return u;
}

// Section 5.5 AST_NODE_ID convention: the node kind each opcode refers to
bool nodeKindFits(const std::string& op, const std::string& kind) {
    if (op == "FUNC_BEGIN" || op == "FUNC_END") return kind == "FUNC_DEF";
    if (op == "ADD" || op == "SUB" || op == "MUL" || op == "DIV") return kind == "BIN_EXPR";
    if (op.compare(0, 4, "CMP_") == 0) return kind == "REL_EXPR";
    if (op == "FIELD_LOAD") return kind == "FIELD_ACCESS";
    if (op == "ASSIGN" || op == "FIELD_STORE") return kind == "ASSIGN_STMT";
    if (op == "JMP" || op == "JMP_FALSE" || op == "LABEL") return kind == "IF_STMT" || kind == "WHILE_STMT";
    if (op == "PARAM" || op == "CALL" || op == "CALL_VOID") return kind == "FUNC_CALL_EXPR" || kind == "CALL_STMT";
    if (op == "RET" || op == "RET_VOID") return kind == "RETURN_STMT";
    return false;
}

// Re-reads the written .ir through IrReader against the .sym and the .ast node
// count, and checks it equals what the builder holds in memory.
void verifyOnDisk(TestContext& ctx, const Unit& u, const std::vector<IRInstruction>& built) {
    AstReader ar;
    ctx.checkTrue(ar.read(u.ast), u.stem + ": .ast re-read (" + ar.getErrorMessage() + ")");
    SymReader sr;
    ctx.checkTrue(sr.read(u.sym, static_cast<int>(ar.getAstNodes().size())),
                  u.stem + ": .sym re-read (" + sr.getErrorMessage() + ")");
    ir_schema::Context c;
    c.symbols = &sr.getSymbolTable();
    c.totalAstNodes = static_cast<int>(ar.getAstNodes().size());
    IrReader r;
    ctx.checkTrue(r.read(u.ir, c), u.stem + ": IrReader accepts the .ir with .sym/.ast context (" +
                                   r.getErrorMessage() + ")");
    ctx.checkEqual(r.getFormatTag(), std::string("ICC_IR"), u.stem + ": tag");
    ctx.checkEqual(r.getSourceFilename(), u.stem + ".citu", u.stem + ": @SOURCE");
    checkProgramsEqual(ctx, r.getInstructions(), built, u.stem + " (disk vs memory)");
    for (const IRInstruction& in : built) {
        const bool inRange = in.astNodeId >= 0 && static_cast<std::size_t>(in.astNodeId) < ar.getAstNodes().size();
        ctx.checkTrue(inRange && nodeKindFits(in.opcode, ar.getAstNodes()[static_cast<std::size_t>(in.astNodeId)].nodeKind),
                      u.stem + " ir[" + std::to_string(in.irId) + "] " + in.opcode + ": AST_NODE_ID " +
                      std::to_string(in.astNodeId) + " has the conventional node kind");
    }
    std::string raw;
    ctx.checkTrue(loadFileBinary(u.ir, raw) && raw.find('\r') == std::string::npos, u.stem + ": .ir uses LF only");
}

// Full pipeline + IrBuilder + on-disk verification; returns the built IR
std::vector<IRInstruction> compile(TestContext& ctx, const std::string& source, const std::string& stem,
                                   const std::vector<std::string>& importSyms = {}) {
    const Unit u = pipeline(ctx, source, stem, importSyms);
    if (!u.ok) {
        return {};
    }
    IrBuilder b;
    ctx.checkTrue(b.build(u.ast, u.sym), stem + ": IrBuilder::build (" + b.getErrorMessage() + ")");
    ctx.checkTrue(b.writeIr(u.ir), stem + ": IrBuilder::writeIr (" + b.getErrorMessage() + ")");
    ctx.checkTrue(!b.hasError() && b.getErrorCode().empty(), stem + ": no error recorded");
    ctx.checkEqual(b.getSourceFilename(), stem + ".citu", stem + ": source filename");
    verifyOnDisk(ctx, u, b.getInstructions());
    return b.getInstructions();
}

std::string brief(const IRInstruction& i) {
    return i.opcode + " " + i.dataType + " " + i.dest + " " + i.arg1 + " " + i.arg2;
}

void checkBrief(TestContext& ctx, const std::vector<IRInstruction>& got, const std::vector<std::string>& expected,
                const std::string& label) {
    ctx.checkEqual(got.size(), expected.size(), label + ": instruction count");
    for (std::size_t i = 0; i < got.size() && i < expected.size(); ++i) {
        ctx.checkEqual(brief(got[i]), expected[i], label + " ir[" + std::to_string(i) + "]");
    }
}

void checkComment(TestContext& ctx, const std::vector<IRInstruction>& got, std::size_t index, const std::string& text,
                  const std::string& label) {
    if (index < got.size()) {
        ctx.checkEqual(got[index].comment, text, label + " ir[" + std::to_string(index) + "].comment");
    } else {
        ctx.fail(label + ": no instruction " + std::to_string(index));
    }
}

void checkGolden(TestContext& ctx, const std::string& fixture, const std::string& stem,
                 const std::vector<IRInstruction>& expected) {
    const std::vector<IRInstruction> got = compile(ctx, readFixture(ctx, fixture), stem);
    checkProgramsEqual(ctx, got, expected, stem);
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(kDir + "/" + stem + ".ir", produced), stem + ": produced .ir readable");
    ctx.checkTrue(loadFileBinary("tests/golden/" + stem + ".ir", golden), stem + ": golden readable");
    ctx.checkTrue(produced == stripCR(golden), stem + ".ir is byte-identical to tests/golden/" + stem + ".ir");
}

// IB1: Section 5.5 "Complete computeHalf.ir"
void testIB1_ComputeHalfGolden(TestContext& ctx) {
    checkGolden(ctx, "tests/fixtures/computeHalf.citu", "computeHalf", computeHalfIr());
}

// IB2: Section 5.5 "Complete audit_module.ir" (incl. %25t0 escaping and the dead-store comment)
void testIB2_AuditModuleGolden(TestContext& ctx) {
    checkGolden(ctx, "tests/fixtures/audit_module.citu", "audit_module", auditIr());
}

// IB3: nested agar/magar, jabtak with both COND forms, per-file label counter
void testIB3_ControlFlow(TestContext& ctx) {
    const char* src =
        "fn int32 main ( ) shro\n"
        "    int32 a\n"
        "    int32 b\n"
        "    a medalo 0\n"
        "    b medalo 10\n"
        "    agar ( a < b ) shro\n"
        "        agar ( a = 0 ) shro\n"
        "            a medalo 1\n"
        "        khtm magar shro\n"
        "            a medalo 2\n"
        "        khtm\n"
        "    khtm\n"
        "    jabtak ( b ) shro\n"
        "        b medalo b - 1\n"
        "        jabtak ( a > 5 ) shro\n"
        "            a medalo a - 1\n"
        "        khtm\n"
        "    khtm\n"
        "    wapis a\n"
        "khtm\n";
    const std::vector<IRInstruction> ir = compile(ctx, src, "ib3_flow");
    checkBrief(ctx, ir, {
        "FUNC_BEGIN int32 fn:main @NONE @NONE",
        "ASSIGN int32 sym:0:a lit:0 @NONE",
        "ASSIGN int32 sym:1:b lit:10 @NONE",
        "CMP_LT int32 %t0 sym:0:a sym:1:b",
        "JMP_FALSE BOOL_COND lbl:L_ENDIF_1 %t0 @NONE",
        "CMP_EQ int32 %t1 sym:0:a lit:0",
        "JMP_FALSE BOOL_COND lbl:L_ELSE_2 %t1 @NONE",
        "ASSIGN int32 sym:0:a lit:1 @NONE",
        "JMP @NONE lbl:L_ENDIF_2 @NONE @NONE",
        "LABEL @NONE lbl:L_ELSE_2 @NONE @NONE",
        "ASSIGN int32 sym:0:a lit:2 @NONE",
        "LABEL @NONE lbl:L_ENDIF_2 @NONE @NONE",
        "LABEL @NONE lbl:L_ENDIF_1 @NONE @NONE",
        "LABEL @NONE lbl:L_WHILE_3 @NONE @NONE",
        "JMP_FALSE int32 lbl:L_ENDWHILE_3 sym:1:b @NONE",
        "SUB int32 %t2 sym:1:b lit:1",
        "ASSIGN int32 sym:1:b %t2 @NONE",
        "LABEL @NONE lbl:L_WHILE_4 @NONE @NONE",
        "CMP_GT int32 %t3 sym:0:a lit:5",
        "JMP_FALSE BOOL_COND lbl:L_ENDWHILE_4 %t3 @NONE",
        "SUB int32 %t4 sym:0:a lit:1",
        "ASSIGN int32 sym:0:a %t4 @NONE",
        "JMP @NONE lbl:L_WHILE_4 @NONE @NONE",
        "LABEL @NONE lbl:L_ENDWHILE_4 @NONE @NONE",
        "JMP @NONE lbl:L_WHILE_3 @NONE @NONE",
        "LABEL @NONE lbl:L_ENDWHILE_3 @NONE @NONE",
        "RET int32 @NONE sym:0:a @NONE",
        "FUNC_END int32 fn:main @NONE @NONE"
    }, "IB3");
    checkComment(ctx, ir, 4, "jump if %t0 is false", "IB3");
    checkComment(ctx, ir, 8, "skip magar block", "IB3");
    checkComment(ctx, ir, 9, "begin magar block", "IB3");
    checkComment(ctx, ir, 12, "end agar block", "IB3");
    checkComment(ctx, ir, 13, "begin jabtak loop", "IB3");
    checkComment(ctx, ir, 14, "jump if sym:1:b is false", "IB3");
    checkComment(ctx, ir, 24, "repeat jabtak loop", "IB3");
    checkComment(ctx, ir, 25, "end jabtak loop", "IB3");
    checkComment(ctx, ir, 5, "a = 0 (operands int32, result BOOL_COND)", "IB3");
}

// IB4: struct field loads and stores, char fields and character literals
void testIB4_StructFieldsAndChars(TestContext& ctx) {
    const char* src =
        "struct Rec shro\n"
        "    char tag\n"
        "    uint16 count\n"
        "khtm\n"
        "fn int32 main ( ) shro\n"
        "    struct Rec r\n"
        "    char c\n"
        "    r.tag medalo 'Z'\n"
        "    r.count medalo r.count + 1\n"
        "    c medalo r.tag\n"
        "    agar ( c = 'Z' ) shro\n"
        "        r.count medalo 0\n"
        "    khtm\n"
        "    wapis 0\n"
        "khtm\n";
    const std::vector<IRInstruction> ir = compile(ctx, src, "ib4_struct");
    checkBrief(ctx, ir, {
        "FUNC_BEGIN int32 fn:main @NONE @NONE",
        "FIELD_STORE char sym:0:r field:0:Rec:0:tag lit:90",
        "FIELD_LOAD uint16 %t0 sym:0:r field:0:Rec:1:count",
        "ADD uint16 %t1 %t0 lit:1",
        "FIELD_STORE uint16 sym:0:r field:0:Rec:1:count %t1",
        "FIELD_LOAD char %t2 sym:0:r field:0:Rec:0:tag",
        "ASSIGN char sym:1:c %t2 @NONE",
        "CMP_EQ char %t3 sym:1:c lit:90",
        "JMP_FALSE BOOL_COND lbl:L_ENDIF_1 %t3 @NONE",
        "FIELD_STORE uint16 sym:0:r field:0:Rec:1:count lit:0",
        "LABEL @NONE lbl:L_ENDIF_1 @NONE @NONE",
        "RET int32 @NONE lit:0 @NONE",
        "FUNC_END int32 fn:main @NONE @NONE"
    }, "IB4");
    checkComment(ctx, ir, 1, "r.tag medalo 'Z'", "IB4");
    checkComment(ctx, ir, 2, "r.count", "IB4");
    checkComment(ctx, ir, 4, "r.count medalo r.count + 1", "IB4");
    checkComment(ctx, ir, 6, "c medalo r.tag", "IB4");
    checkComment(ctx, ir, 7, "c = 'Z' (operands char, result BOOL_COND)", "IB4");
}

// IB5: void and value calls, multi-argument and nested calls, call statements
void testIB5_Calls(TestContext& ctx) {
    const char* src =
        "fn int32 add ( int32 a , int32 b ) shro\n"
        "    wapis a + b\n"
        "khtm\n"
        "fn khali log ( int32 v ) shro\n"
        "    wapis khali\n"
        "khtm\n"
        "fn int32 zero ( ) shro\n"
        "    wapis 0\n"
        "khtm\n"
        "fn int32 main ( ) shro\n"
        "    int32 r\n"
        "    r medalo add ( add ( 1 , 2 ) , zero ( ) )\n"
        "    log ( r )\n"
        "    add ( r , 3 )\n"
        "    zero ( )\n"
        "    wapis r\n"
        "khtm\n";
    const std::vector<IRInstruction> ir = compile(ctx, src, "ib5_calls");
    checkBrief(ctx, ir, {
        "FUNC_BEGIN int32 fn:add @NONE @NONE",
        "ADD int32 %t0 sym:0:a sym:1:b",
        "RET int32 @NONE %t0 @NONE",
        "FUNC_END int32 fn:add @NONE @NONE",
        "FUNC_BEGIN khali fn:log @NONE @NONE",
        "RET_VOID khali @NONE @NONE @NONE",
        "FUNC_END khali fn:log @NONE @NONE",
        "FUNC_BEGIN int32 fn:zero @NONE @NONE",
        "RET int32 @NONE lit:0 @NONE",
        "FUNC_END int32 fn:zero @NONE @NONE",
        "FUNC_BEGIN int32 fn:main @NONE @NONE",
        "PARAM int32 @NONE lit:1 argc:0",
        "PARAM int32 @NONE lit:2 argc:1",
        "CALL int32 %t0 fn:add argc:2",
        "CALL int32 %t1 fn:zero argc:0",
        "PARAM int32 @NONE %t0 argc:0",
        "PARAM int32 @NONE %t1 argc:1",
        "CALL int32 %t2 fn:add argc:2",
        "ASSIGN int32 sym:3:r %t2 @NONE",
        "PARAM int32 @NONE sym:3:r argc:0",
        "CALL_VOID khali @NONE fn:log argc:1",
        "PARAM int32 @NONE sym:3:r argc:0",
        "PARAM int32 @NONE lit:3 argc:1",
        "CALL int32 %t3 fn:add argc:2",
        "CALL int32 %t4 fn:zero argc:0",
        "RET int32 @NONE sym:3:r @NONE",
        "FUNC_END int32 fn:main @NONE @NONE"
    }, "IB5");
    checkComment(ctx, ir, 11, "argument 0 of add", "IB5");
    checkComment(ctx, ir, 14, "zero ( )", "IB5");
    checkComment(ctx, ir, 17, "add ( add ( 1 , 2 ) , zero ( ) )", "IB5");
    checkComment(ctx, ir, 18, "r medalo add ( add ( 1 , 2 ) , zero ( ) )", "IB5");
    checkComment(ctx, ir, 20, "log ( r )", "IB5");
    checkComment(ctx, ir, 23, "add ( r , 3 ) (result unused)", "IB5");
    checkComment(ctx, ir, 24, "zero ( ) (result unused)", "IB5");
}

// IB6: constant expressions (Phase 3 folded values become lit:), INT_LITERAL
// defaulting, operator grouping in comments, standalone shro ... khtm blocks
void testIB6_ConstantsAndBlocks(TestContext& ctx) {
    const char* src =
        "fn int16 calc ( int16 x ) shro\n"
        "    int16 y\n"
        "    y medalo 0 - 32768\n"
        "    y medalo ( x + 2 * 3 ) * ( x - ( 1 - x ) )\n"
        "    shro\n"
        "        int16 z\n"
        "        z medalo y / 2\n"
        "        y medalo z\n"
        "    khtm\n"
        "    agar ( 1 = 1 ) shro\n"
        "        y medalo 70000 / 10 - 6990\n"
        "    khtm\n"
        "    jabtak ( 0 ) shro\n"
        "        y medalo y\n"
        "    khtm\n"
        "    wapis y\n"
        "khtm\n";
    const std::vector<IRInstruction> ir = compile(ctx, src, "ib6_const");
    checkBrief(ctx, ir, {
        "FUNC_BEGIN int16 fn:calc @NONE @NONE",
        "ASSIGN int16 sym:1:y lit:-32768 @NONE",
        "ADD int16 %t0 sym:0:x lit:6",
        "SUB int16 %t1 lit:1 sym:0:x",
        "SUB int16 %t2 sym:0:x %t1",
        "MUL int16 %t3 %t0 %t2",
        "ASSIGN int16 sym:1:y %t3 @NONE",
        "DIV int16 %t4 sym:1:y lit:2",
        "ASSIGN int16 sym:2:z %t4 @NONE",
        "ASSIGN int16 sym:1:y sym:2:z @NONE",
        "CMP_EQ int32 %t5 lit:1 lit:1",
        "JMP_FALSE BOOL_COND lbl:L_ENDIF_1 %t5 @NONE",
        "ASSIGN int16 sym:1:y lit:10 @NONE",
        "LABEL @NONE lbl:L_ENDIF_1 @NONE @NONE",
        "LABEL @NONE lbl:L_WHILE_2 @NONE @NONE",
        "JMP_FALSE int32 lbl:L_ENDWHILE_2 lit:0 @NONE",
        "ASSIGN int16 sym:1:y sym:1:y @NONE",
        "JMP @NONE lbl:L_WHILE_2 @NONE @NONE",
        "LABEL @NONE lbl:L_ENDWHILE_2 @NONE @NONE",
        "RET int16 @NONE sym:1:y @NONE",
        "FUNC_END int16 fn:calc @NONE @NONE"
    }, "IB6");
    checkComment(ctx, ir, 1, "y medalo 0 - 32768", "IB6");
    checkComment(ctx, ir, 2, "x + 2 * 3", "IB6");
    checkComment(ctx, ir, 4, "x - ( 1 - x )", "IB6");
    checkComment(ctx, ir, 5, "( x + 2 * 3 ) * ( x - ( 1 - x ) )", "IB6");
    checkComment(ctx, ir, 8, "z medalo y / 2", "IB6");
    checkComment(ctx, ir, 15, "jump if lit:0 is false", "IB6");
}

// IB7: two-file program — external function call and imported struct
void testIB7_MultiFile(TestContext& ctx) {
    const Unit lib = pipeline(ctx, readFixture(ctx, "tests/fixtures/multi_lib.citu"), "multi_lib");
    if (!lib.ok) {
        return;
    }
    const std::vector<IRInstruction> libIr = compile(ctx, readFixture(ctx, "tests/fixtures/multi_lib.citu"), "multi_lib");
    checkBrief(ctx, libIr, {
        "FUNC_BEGIN int32 fn:manhattan @NONE @NONE",
        "ADD int32 %t0 sym:0:a sym:1:b",
        "RET int32 @NONE %t0 @NONE",
        "FUNC_END int32 fn:manhattan @NONE @NONE"
    }, "IB7 multi_lib");
    const std::vector<IRInstruction> appIr =
        compile(ctx, readFixture(ctx, "tests/fixtures/multi_app.citu"), "multi_app", {lib.sym});
    checkBrief(ctx, appIr, {
        "FUNC_BEGIN int32 fn:main @NONE @NONE",
        "FIELD_STORE int32 sym:0:p field:0:Point:0:x lit:3",
        "FIELD_STORE int32 sym:0:p field:0:Point:1:y lit:4",
        "FIELD_LOAD int32 %t0 sym:0:p field:0:Point:0:x",
        "FIELD_LOAD int32 %t1 sym:0:p field:0:Point:1:y",
        "PARAM int32 @NONE %t0 argc:0",
        "PARAM int32 @NONE %t1 argc:1",
        "CALL int32 %t2 fn:manhattan argc:2",
        "RET int32 @NONE %t2 @NONE",
        "FUNC_END int32 fn:main @NONE @NONE"
    }, "IB7 multi_app");
    checkComment(ctx, appIr, 7, "manhattan ( p.x , p.y )", "IB7");
}

// IB8: every example program and min_return, re-validated on disk
void testIB8_AllSamples(TestContext& ctx) {
    struct Sample { const char* path; const char* stem; std::size_t instrs; };
    const std::vector<Sample> samples = {
        {"examples/prog1_geometry.citu", "prog1_geometry", 37},
        {"examples/prog2_payroll.citu", "prog2_payroll", 44},
        {"examples/prog3_grades.citu", "prog3_grades", 46},
        {"tests/fixtures/min_return.citu", "min_return", 3}
    };
    for (const Sample& s : samples) {
        const std::vector<IRInstruction> ir = compile(ctx, readFixture(ctx, s.path), s.stem);
        ctx.checkEqual(ir.size(), s.instrs, std::string(s.stem) + ": instruction count");
    }
    const std::vector<IRInstruction> min = compile(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    checkBrief(ctx, min, {
        "FUNC_BEGIN int32 fn:main @NONE @NONE",
        "RET int32 @NONE lit:0 @NONE",
        "FUNC_END int32 fn:main @NONE @NONE"
    }, "IB8 min_return");
    // prog3's auditRecord is the audit_module function: same IR apart from AST_NODE_IDs
    const std::vector<IRInstruction> p3 = compile(ctx, readFixture(ctx, "examples/prog3_grades.citu"), "prog3_grades");
    const std::vector<IRInstruction> audit = auditIr();
    std::size_t begin = p3.size();
    for (std::size_t i = 0; i < p3.size(); ++i) {
        if (p3[i].opcode == "FUNC_BEGIN" && p3[i].dest == "fn:auditRecord") {
            begin = i;
        }
    }
    ctx.checkTrue(begin + audit.size() <= p3.size(), "IB8: prog3 contains auditRecord");
    for (std::size_t k = 0; k < audit.size() && begin + k < p3.size(); ++k) {
        const IRInstruction& a = p3[begin + k];
        const IRInstruction& b = audit[k];
        // symbol IDs and label numbers are file-local, so compare opcode, type and comment
        ctx.checkEqual(a.opcode + " " + a.dataType, b.opcode + " " + b.dataType,
                       "IB8 prog3 auditRecord ir[" + std::to_string(k) + "]");
        ctx.checkEqual(a.comment, b.comment, "IB8 prog3 auditRecord comment " + std::to_string(k));
    }
}

// IB9: missing and inconsistent inputs
void testIB9_Failures(TestContext& ctx) {
    const Unit half = pipeline(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    const Unit min = pipeline(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    const std::string src = readFixture(ctx, "tests/fixtures/min_return.citu");
    const Unit twinA = pipeline(ctx, src, "twinA");
    const Unit twinB = pipeline(ctx, src, "twinB");
    if (!half.ok || !min.ok || !twinA.ok || !twinB.ok) {
        return;
    }
    auto expectFail = [&](const std::string& ast, const std::string& sym, const std::string& label) {
        IrBuilder b;
        ctx.checkTrue(!b.build(ast, sym), label + ": build must fail");
        ctx.checkTrue(b.hasError() && !b.getErrorMessage().empty(), label + ": diagnostic recorded");
        const std::string code = b.getErrorCode();
        ctx.checkTrue(b.getInstructions().empty() && b.getSourceFilename().empty(), label + ": no partial state");
        ctx.checkTrue(!b.writeIr(kDir + "/never.ir"), label + ": writeIr refused after failed build");
        ctx.checkTrue(!fileExists(kDir + "/never.ir"), label + ": no .ir written");
        return code;
    };
    ctx.checkEqual(expectFail(kDir + "/absent.ast", half.sym, "IB9_missing_ast"), std::string(""),
                   "IB9: missing .ast is an OS I/O error (empty code)");
    ctx.checkEqual(expectFail(half.ast, kDir + "/absent.sym", "IB9_missing_sym"), std::string(""),
                   "IB9: missing .sym is an OS I/O error (empty code)");
    const std::string wrongCount = expectFail(half.ast, min.sym, "IB9_sym_of_other_module");
    ctx.checkTrue(wrongCount.compare(0, 9, "FATAL_IO_") == 0, "IB9: NODE_TYPES != @TOTAL_NODES -> FATAL_IO_* (" +
                                                              wrongCount + ")");
    ctx.checkEqual(expectFail(twinA.ast, twinB.sym, "IB9_source_mismatch"), kInv,
                   "IB9: .sym @SOURCE differs from .ast @SOURCE");

    std::string ast;
    ctx.checkTrue(loadFileBinary(half.ast, ast), "IB9: read .ast");
    const std::string badAst = kDir + "/bad_header.ast";
    ctx.checkTrue(writeRawFileBinary(badAst, mutate(ctx, ast, "@FORMAT | ICC_AST | v1.0", "@FORMAT | ICC_AST | v9.9", "IB9")),
                  "IB9: write malformed .ast");
    ctx.checkEqual(expectFail(badAst, half.sym, "IB9_malformed_ast"), std::string("FATAL_IO_FORMAT_MISMATCH"),
                   "IB9: AstReader error propagated");
    std::remove(badAst.c_str());

    IrBuilder fresh;
    ctx.checkTrue(!fresh.writeIr(kDir + "/never.ir"), "IB9: writeIr without build refused");
    ctx.checkTrue(!fileExists(kDir + "/never.ir"), "IB9: nothing written");

    IrBuilder b;
    ctx.checkTrue(b.build(half.ast, half.sym), "IB9: build computeHalf (" + b.getErrorMessage() + ")");
    ctx.checkTrue(!b.writeIr(kDir + "/no_such_dir/computeHalf.ir"), "IB9: write into a missing directory fails");
    ctx.checkEqual(b.getErrorCode(), std::string(""), "IB9: OS write failure has empty code");
    ctx.checkTrue(b.writeIr(half.ir), "IB9: the built IR can still be written (" + b.getErrorMessage() + ")");
    ctx.checkTrue(!b.hasError(), "IB9: successful write clears the error");
}

// IB10: instance reuse across success and failure
void testIB10_Reuse(TestContext& ctx) {
    const Unit audit = pipeline(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    const Unit half = pipeline(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    if (!audit.ok || !half.ok) {
        return;
    }
    IrBuilder b;
    ctx.checkTrue(b.build(audit.ast, audit.sym), "IB10: first build");
    checkProgramsEqual(ctx, b.getInstructions(), auditIr(), "IB10 first");
    ctx.checkTrue(!b.build(half.ast, audit.sym), "IB10: mismatched inputs fail");
    ctx.checkTrue(b.getInstructions().empty() && b.getSourceFilename().empty(), "IB10: failure clears the IR");
    ctx.checkTrue(b.build(half.ast, half.sym), "IB10: recovery build (" + b.getErrorMessage() + ")");
    ctx.checkTrue(!b.hasError() && b.getErrorCode().empty() && b.getErrorMessage().empty(), "IB10: error state reset");
    checkProgramsEqual(ctx, b.getInstructions(), computeHalfIr(), "IB10 recovery");
    ctx.checkTrue(b.writeIr(half.ir), "IB10: write");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(half.ir, produced) && loadFileBinary("tests/golden/computeHalf.ir", golden) &&
                  produced == stripCR(golden), "IB10: reused instance reproduces computeHalf.ir byte-for-byte");
    ctx.checkTrue(b.build(half.ast, half.sym), "IB10: rebuild of the same module");
    ctx.checkEqual(b.getInstructions().size(), static_cast<std::size_t>(5), "IB10: no accumulated instructions");
    ctx.checkEqual(b.getInstructions()[1].dest, std::string("%t0"), "IB10: temporaries restart at %t0");
}

} // namespace

int main() {
    ensureDir();
    return runSuite("ICC Phase 4 (Stage 4B) IrBuilder Test Suite", {
        {"IB1_ComputeHalf_Golden_Byte_For_Byte", testIB1_ComputeHalfGolden},
        {"IB2_AuditModule_Golden_Byte_For_Byte", testIB2_AuditModuleGolden},
        {"IB3_Nested_Agar_Magar_And_Jabtak", testIB3_ControlFlow},
        {"IB4_Struct_Fields_And_Char_Literals", testIB4_StructFieldsAndChars},
        {"IB5_Void_Value_Nested_And_Statement_Calls", testIB5_Calls},
        {"IB6_Constants_Grouping_And_Standalone_Blocks", testIB6_ConstantsAndBlocks},
        {"IB7_Multi_File_External_Call_And_Struct", testIB7_MultiFile},
        {"IB8_All_Samples_Revalidated_On_Disk", testIB8_AllSamples},
        {"IB9_Missing_And_Inconsistent_Inputs", testIB9_Failures},
        {"IB10_Instance_Reuse", testIB10_Reuse}
    });
}
