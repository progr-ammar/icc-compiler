#ifndef ICC_IR_TEST_SUPPORT_H
#define ICC_IR_TEST_SUPPORT_H

// Shared fixtures for test_ir_writer.cpp and test_ir_reader.cpp (Stage 4A).

#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define ICC_IR_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ICC_IR_MKDIR(path) mkdir(path, 0755)
#endif

#include "ast_reader.h"
#include "ast_writer.h"
#include "ir.h"
#include "ir_schema.h"
#include "lex_writer.h"
#include "lexer.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym.h"
#include "sym_reader.h"
#include "sym_test_support.h"

namespace irtest {

using symtest::TestContext;

inline const std::string& scratchDir() {
    static const std::string kDir = "build/test_ir";
    return kDir;
}

inline void ensureScratchDir() {
    ICC_IR_MKDIR("build");
    ICC_IR_MKDIR(scratchDir().c_str());
}

inline IRInstruction ins(int id, const char* op, const char* dt, const char* dest, const char* a1,
                         const char* a2, int node, const char* comment) {
    IRInstruction i;
    i.irId = id;
    i.opcode = op;
    i.dataType = dt;
    i.dest = dest;
    i.arg1 = a1;
    i.arg2 = a2;
    i.astNodeId = node;
    i.comment = comment;
    return i;
}

// Section 5.5 "Complete computeHalf.ir" (5 instructions), field for field
inline std::vector<IRInstruction> computeHalfIr() {
    return {
        ins(0, "FUNC_BEGIN", "uint32", "fn:computeHalf", "@NONE", "@NONE", 1, "fn uint32 computeHalf"),
        ins(1, "DIV", "uint32", "%t0", "sym:0:base", "lit:2", 9, "base / 2"),
        ins(2, "ASSIGN", "uint32", "sym:1:res", "%t0", "@NONE", 7, "res medalo base / 2"),
        ins(3, "RET", "uint32", "@NONE", "sym:1:res", "@NONE", 12, "wapis res"),
        ins(4, "FUNC_END", "uint32", "fn:computeHalf", "@NONE", "@NONE", 1, "end fn computeHalf")
    };
}

// Section 5.5 "Complete audit_module.ir" (8 instructions)
inline std::vector<IRInstruction> auditIr() {
    return {
        ins(0, "FUNC_BEGIN", "khali", "fn:auditRecord", "@NONE", "@NONE", 1, "fn khali auditRecord"),
        ins(1, "CMP_NE", "int32", "%t0", "sym:0:currentMarks", "lit:100", 8,
            "currentMarks != 100 (operands int32, result BOOL_COND)"),
        ins(2, "JMP_FALSE", "BOOL_COND", "lbl:L_ENDIF_1", "%t0", "@NONE", 7, "jump if %t0 is false"),
        ins(3, "SUB", "int32", "%t1", "lit:100", "sym:0:currentMarks", 16, "100 - currentMarks"),
        ins(4, "ASSIGN", "int32", "sym:1:margin", "%t1", "@NONE", 14, "dead store to margin"),
        ins(5, "LABEL", "@NONE", "lbl:L_ENDIF_1", "@NONE", "@NONE", 7, "end agar block"),
        ins(6, "RET_VOID", "khali", "@NONE", "@NONE", "@NONE", 19, "wapis khali"),
        ins(7, "FUNC_END", "khali", "fn:auditRecord", "@NONE", "@NONE", 1, "end fn auditRecord")
    };
}

// Section 5.5 "Complete audit_module.opt1.ir" (3 instructions)
inline std::vector<IRInstruction> auditOpt1Ir() {
    return {
        ins(0, "FUNC_BEGIN", "khali", "fn:auditRecord", "@NONE", "@NONE", 1, "fn khali auditRecord"),
        ins(1, "RET_VOID", "khali", "@NONE", "@NONE", "@NONE", 19, "wapis khali"),
        ins(2, "FUNC_END", "khali", "fn:auditRecord", "@NONE", "@NONE", 1, "end fn auditRecord")
    };
}

// A Citu module exercising structs, calls (value and khali), branches and a loop,
// and a hand-written IR for it that follows the Section 5.5 lowering conventions.
// Symbols (Phase 3): 0 a, 1 b (add), 2 x (noop), 3 bx, 4 r (main).
inline const char* richSource() {
    return "struct Box shro\n"
           "    int32 w\n"
           "    char c\n"
           "khtm\n"
           "fn int32 add ( int32 a , int32 b ) shro\n"
           "    wapis a + b\n"
           "khtm\n"
           "fn khali noop ( int16 x ) shro\n"
           "    wapis khali\n"
           "khtm\n"
           "fn int32 main ( ) shro\n"
           "    struct Box bx\n"
           "    int32 r\n"
           "    bx.w medalo add ( 1 , 2 )\n"
           "    agar ( bx.w > 2 ) shro\n"
           "        noop ( 7 )\n"
           "    khtm\n"
           "    jabtak ( r ) shro\n"
           "        r medalo r - 1\n"
           "    khtm\n"
           "    wapis bx.w\n"
           "khtm\n";
}

inline std::vector<IRInstruction> richIr() {
    return {
        ins(0, "FUNC_BEGIN", "int32", "fn:add", "@NONE", "@NONE", -1, "fn int32 add"),
        ins(1, "ADD", "int32", "%t0", "sym:0:a", "sym:1:b", -1, "a + b"),
        ins(2, "RET", "int32", "@NONE", "%t0", "@NONE", -1, "wapis a + b"),
        ins(3, "FUNC_END", "int32", "fn:add", "@NONE", "@NONE", -1, "end fn add"),
        ins(4, "FUNC_BEGIN", "khali", "fn:noop", "@NONE", "@NONE", -1, "fn khali noop"),
        ins(5, "RET_VOID", "khali", "@NONE", "@NONE", "@NONE", -1, "wapis khali"),
        ins(6, "FUNC_END", "khali", "fn:noop", "@NONE", "@NONE", -1, "end fn noop"),
        ins(7, "FUNC_BEGIN", "int32", "fn:main", "@NONE", "@NONE", -1, "fn int32 main"),
        ins(8, "PARAM", "int32", "@NONE", "lit:1", "argc:0", -1, "argument 0"),
        ins(9, "PARAM", "int32", "@NONE", "lit:2", "argc:1", -1, "argument 1"),
        ins(10, "CALL", "int32", "%t0", "fn:add", "argc:2", -1, "add ( 1 , 2 )"),
        ins(11, "FIELD_STORE", "int32", "sym:3:bx", "field:0:Box:0:w", "%t0", -1, "bx.w medalo ..."),
        ins(12, "FIELD_LOAD", "int32", "%t1", "sym:3:bx", "field:0:Box:0:w", -1, "bx.w"),
        ins(13, "CMP_GT", "int32", "%t2", "%t1", "lit:2", -1, "bx.w > 2"),
        ins(14, "JMP_FALSE", "BOOL_COND", "lbl:L_ENDIF_1", "%t2", "@NONE", -1, "jump if false"),
        ins(15, "PARAM", "int16", "@NONE", "lit:7", "argc:0", -1, "argument 0"),
        ins(16, "CALL_VOID", "khali", "@NONE", "fn:noop", "argc:1", -1, "noop ( 7 )"),
        ins(17, "LABEL", "@NONE", "lbl:L_ENDIF_1", "@NONE", "@NONE", -1, "end agar block"),
        ins(18, "LABEL", "@NONE", "lbl:L_WHILE_2", "@NONE", "@NONE", -1, "loop head"),
        ins(19, "JMP_FALSE", "int32", "lbl:L_ENDWHILE_2", "sym:4:r", "@NONE", -1, "jabtak ( r )"),
        ins(20, "SUB", "int32", "%t3", "sym:4:r", "lit:1", -1, "r - 1"),
        ins(21, "ASSIGN", "int32", "sym:4:r", "%t3", "@NONE", -1, "r medalo ..."),
        ins(22, "JMP", "@NONE", "lbl:L_WHILE_2", "@NONE", "@NONE", -1, "loop back"),
        ins(23, "LABEL", "@NONE", "lbl:L_ENDWHILE_2", "@NONE", "@NONE", -1, "loop exit"),
        ins(24, "FIELD_LOAD", "int32", "%t4", "sym:3:bx", "field:0:Box:0:w", -1, "bx.w"),
        ins(25, "RET", "int32", "@NONE", "%t4", "@NONE", -1, "wapis bx.w"),
        ins(26, "FUNC_END", "int32", "fn:main", "@NONE", "@NONE", -1, "end fn main")
    };
}

// The .sym / .ast cross-check data of one module, produced by the real Phase 2-3
// pipeline into build/test_ir/ and read back from disk (file-decoupled).
struct ModuleContext {
    bool ok = false;
    SymbolTable symbols;
    int totalAstNodes = -1;

    ir_schema::Context context() const {
        ir_schema::Context c;
        c.symbols = &symbols;
        c.totalAstNodes = totalAstNodes;
        return c;
    }
};

inline ModuleContext buildModule(TestContext& ctx, const std::string& source, const std::string& stem) {
    ensureScratchDir();
    ModuleContext m;
    const std::string base = scratchDir() + "/" + stem;
    const std::string name = stem + ".citu";
    Lexer lexer(source, name);
    LexWriter lw;
    Parser parser;
    AstWriter aw;
    SemanticAnalyzer sa;
    if (!lexer.scanTokens() || !lw.write(base + ".lex", name, lexer.getTokens()) ||
        !parser.parseFromLexFile(base + ".lex") ||
        !aw.write(base + ".ast", parser.getSourceFilename(), parser.getAstNodes()) ||
        !sa.analyze(base + ".ast", base + ".lex") || !sa.writeSym(base + ".sym")) {
        ctx.fail(stem + ": Phase 2-3 pipeline failed: " + lexer.getErrorMessage() + parser.getErrorMessage() +
                 sa.getErrorMessage());
        return m;
    }
    SymReader sr;
    AstReader ar;
    if (!ar.read(base + ".ast") || !sr.read(base + ".sym", static_cast<int>(ar.getAstNodes().size()))) {
        ctx.fail(stem + ": cannot read back .ast/.sym: " + ar.getErrorMessage() + sr.getErrorMessage());
        return m;
    }
    m.symbols = sr.getSymbolTable();
    m.totalAstNodes = static_cast<int>(ar.getAstNodes().size());
    m.ok = true;
    return m;
}

inline std::string readFixture(TestContext& ctx, const std::string& path) {
    std::string s;
    ctx.checkTrue(symtest::loadFileBinary(path, s), "read " + path + " (run from repo root)");
    return s;
}

inline void checkProgramsEqual(TestContext& ctx, const std::vector<IRInstruction>& a,
                               const std::vector<IRInstruction>& b, const std::string& label) {
    ctx.checkEqual(a.size(), b.size(), label + ": instruction count");
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        const std::string p = label + " ir[" + std::to_string(i) + "]";
        ctx.checkEqual(a[i].irId, b[i].irId, p + ".irId");
        ctx.checkEqual(a[i].opcode, b[i].opcode, p + ".opcode");
        ctx.checkEqual(a[i].dataType, b[i].dataType, p + ".dataType");
        ctx.checkEqual(a[i].dest, b[i].dest, p + ".dest");
        ctx.checkEqual(a[i].arg1, b[i].arg1, p + ".arg1");
        ctx.checkEqual(a[i].arg2, b[i].arg2, p + ".arg2");
        ctx.checkEqual(a[i].astNodeId, b[i].astNodeId, p + ".astNodeId");
        ctx.checkEqual(a[i].comment, b[i].comment, p + ".comment");
    }
}

} // namespace irtest

#endif // ICC_IR_TEST_SUPPORT_H
