// Phase 4 Stage 4C: CodeGen 1 test suite (Specification v1.4, Sections 4.1 and 5.6; Option A).
// Run from the repository root (reads examples/, tests/fixtures/ and tests/golden/,
// writes build/test_codegen1/).
//
// Every module goes through the real file-decoupled pipeline:
//   source -> .lex -> .ast -> .sym -> IrBuilder -> .ir
//          -> CodeGen1 (IrReader + SymReader) -> AsmWriter -> .cg1.asm
//          -> AsmReader (validated against the module's .ast node count)

#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define ICC_CG_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ICC_CG_MKDIR(path) mkdir(path, 0755)
#endif

#include "asm.h"
#include "asm_reader.h"
#include "asm_schema.h"
#include "asm_test_support.h"
#include "ast_writer.h"
#include "codegen1.h"
#include "ir_builder.h"
#include "lex_writer.h"
#include "lexer.h"
#include "parser.h"
#include "semantic_analyzer.h"
#include "sym_test_support.h"

using namespace symtest;
using namespace asmtest;

namespace {

const std::string kDir = "build/test_codegen1";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";

struct Unit {
    bool ok = false;
    std::string stem;
    std::string lex, ast, sym, ir, cg1;
};

std::string readFixture(TestContext& ctx, const std::string& path) {
    std::string s;
    ctx.checkTrue(loadFileBinary(path, s), "read " + path + " (run from repo root)");
    return s;
}

// Phases 2-4B on disk: <stem>.lex, .ast, .sym (importing earlier .sym files) and .ir
Unit pipeline(TestContext& ctx, const std::string& source, const std::string& stem,
              const std::vector<std::string>& importSyms = {}) {
    Unit u;
    u.stem = stem;
    const std::string base = kDir + "/" + stem;
    u.lex = base + ".lex";
    u.ast = base + ".ast";
    u.sym = base + ".sym";
    u.ir = base + ".ir";
    u.cg1 = base + ".cg1.asm";
    const std::string name = stem + ".citu";
    Lexer lexer(source, name);
    LexWriter lw;
    Parser parser;
    AstWriter aw;
    SemanticAnalyzer sa;
    IrBuilder ib;
    if (!lexer.scanTokens() || !lw.write(u.lex, name, lexer.getTokens()) || !parser.parseFromLexFile(u.lex) ||
        !aw.write(u.ast, parser.getSourceFilename(), parser.getAstNodes()) || !sa.analyze(u.ast, u.lex, importSyms) ||
        !sa.writeSym(u.sym) || !ib.build(u.ast, u.sym) || !ib.writeIr(u.ir)) {
        ctx.fail(stem + ": Phase 2-4B pipeline failed: " + lexer.getErrorMessage() + parser.getErrorMessage() +
                 sa.getErrorMessage() + ib.getErrorMessage());
        return u;
    }
    u.ok = true;
    return u;
}

// CodeGen 1 + AsmWriter, then AsmReader re-validation with the .ast node count
AsmModule compile(TestContext& ctx, const std::string& source, const std::string& stem,
                  const std::vector<std::string>& importSyms = {}, CodeGen1* keep = nullptr) {
    const Unit u = pipeline(ctx, source, stem, importSyms);
    if (!u.ok) {
        return AsmModule();
    }
    CodeGen1 local;
    CodeGen1& cg = keep ? *keep : local;
    ctx.checkTrue(cg.generate(u.ir, u.sym), stem + ": CodeGen1::generate (" + cg.getErrorMessage() + ")");
    ctx.checkTrue(cg.writeAsm(u.cg1), stem + ": CodeGen1::writeAsm (" + cg.getErrorMessage() + ")");
    ctx.checkTrue(!cg.hasError() && cg.getErrorCode().empty(), stem + ": no error recorded");
    asm_schema::Context c;
    c.totalAstNodes = static_cast<int>(cg.getLayout().nodeTypes.size());
    AsmReader r;
    ctx.checkTrue(r.read(u.cg1, c), stem + ": AsmReader accepts the .cg1.asm with @TOTAL_NODES " +
                                    std::to_string(c.totalAstNodes) + " (" + r.getErrorMessage() + ")");
    checkModulesEqual(ctx, r.getModule(), cg.getModule(), stem + " (disk vs memory)");
    std::string raw;
    ctx.checkTrue(loadFileBinary(u.cg1, raw) && raw.find('\r') == std::string::npos, stem + ": LF only");
    ctx.checkEqual(r.getModule().format, std::string("ICC_CG1_ASM"), stem + ": tag");
    ctx.checkEqual(r.getModule().source, stem + ".citu", stem + ": @SOURCE");
    return cg.getModule();
}

std::vector<std::string> texts(const AsmModule& m) {
    std::vector<std::string> t;
    for (const AsmRecord& r : m.records) {
        t.push_back(r.nasmText);
    }
    return t;
}

// The NASM texts of `seq` appear contiguously, in order, somewhere in the module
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

const AsmRecord* findRecord(const AsmModule& m, const std::string& text) {
    for (const AsmRecord& r : m.records) {
        if (r.nasmText == text) {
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

const MemSymInfo* symNamed(const AsmModule& m, const std::string& func, const std::string& name) {
    for (const MemSymInfo& s : m.memSyms) {
        if (s.enclosingFunc == func && s.identName == name) {
            return &s;
        }
    }
    return nullptr;
}

std::size_t countText(const AsmModule& m, const std::string& prefix) {
    std::size_t n = 0;
    for (const AsmRecord& r : m.records) {
        n += (r.nasmText.compare(0, prefix.size(), prefix) == 0) ? 1 : 0;
    }
    return n;
}

// CG1: Section 5.6-F "computeHalf.cg1.asm" reproduced byte-for-byte
void testCG1_ComputeHalfGolden(TestContext& ctx) {
    CodeGen1 cg;
    const AsmModule m = compile(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf", {}, &cg);
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(kDir + "/computeHalf.cg1.asm", produced), "CG1: produced readable");
    ctx.checkTrue(loadFileBinary("tests/golden/computeHalf.cg1.asm", golden), "CG1: golden readable");
    ctx.checkTrue(produced == stripCR(golden), "CG1: computeHalf.cg1.asm is byte-identical to the golden file");
    AsmReader r;
    ctx.checkTrue(r.read("tests/golden/computeHalf.cg1.asm"), "CG1: golden readable by AsmReader");
    checkModulesEqual(ctx, m, r.getModule(), "CG1 vs golden");
    // Phase 4 layout fields of Section 4.1 (not serialized to .sym)
    const SymbolTable& t = cg.getLayout();
    ctx.checkEqual(t.functions.size(), static_cast<std::size_t>(1), "CG1: one function");
    if (t.functions.size() == 1 && t.symbols.size() == 2) {
        ctx.checkEqual(t.functions[0].stackFrameBytes, 8, "CG1: stackFrameBytes");
        ctx.checkEqual(t.symbols[0].ebpOffset, 8, "CG1: base ebpOffset");
        ctx.checkEqual(t.symbols[0].byteSize, 4, "CG1: base byteSize");
        ctx.checkEqual(t.symbols[1].ebpOffset, -4, "CG1: res ebpOffset");
    }
}

// CG2: memory map — struct field slots, true widths, parameters, locals, temporaries
void testCG2_MemoryMap(TestContext& ctx) {
    const char* src =
        "struct Rec shro\n"
        "    char tag\n"
        "    int16 small\n"
        "    uint32 big\n"
        "khtm\n"
        "fn int16 layout ( ) shro\n"
        "    char c\n"
        "    struct Rec r\n"
        "    uint16 u\n"
        "    r.small medalo 0 - 7\n"
        "    r.tag medalo 'k'\n"
        "    c medalo r.tag\n"
        "    u medalo 9\n"
        "    wapis r.small - 1\n"
        "khtm\n";
    CodeGen1 cg;
    const AsmModule m = compile(ctx, src, "cg2_layout", {}, &cg);
    ctx.checkEqual(m.memStructs.size(), static_cast<std::size_t>(1), "CG2: one @MEM_STRUCT");
    if (!m.memStructs.empty()) {
        ctx.checkEqual(m.memStructs[0].structName, std::string("Rec"), "CG2: struct name");
        ctx.checkEqual(m.memStructs[0].totalSlotBytes, 12, "CG2: 3 fields x 4-byte slots");
        ctx.checkEqual(m.memStructs[0].fieldLayout, std::string("tag:0:1,small:4:2,big:8:4"), "CG2: FIELD_LAYOUT");
    }
    // c (char) -4; r (12 bytes) -16..-4 -> field 0 at -16; u (uint16) -20; temps after
    const MemSymInfo* c = symNamed(m, "layout", "c");
    const MemSymInfo* r = symNamed(m, "layout", "r");
    const MemSymInfo* u = symNamed(m, "layout", "u");
    ctx.checkTrue(c && c->archByteSize == 1 && c->ebpOffset == -4, "CG2: c is 1 byte at -4");
    ctx.checkTrue(r && r->archByteSize == 12 && r->ebpOffset == -16, "CG2: r is 12 bytes at -16");
    ctx.checkTrue(u && u->archByteSize == 2 && u->ebpOffset == -20, "CG2: u is 2 bytes at -20");
    ctx.checkEqual(m.memTemps.size(), static_cast<std::size_t>(3), "CG2: %t0 .. %t2");
    if (m.memTemps.size() == 3) {
        ctx.checkEqual(m.memTemps[0].ebpOffset, -24, "CG2: %t0 after the locals");
        ctx.checkEqual(m.memTemps[2].ebpOffset, -32, "CG2: %t2");
    }
    ctx.checkEqual(frameOf(m, "layout"), 32, "CG2: STACK_FRAME_BYTES");
    checkSequence(ctx, m, {"push ebp", "mov ebp, esp", "sub esp, 32"}, "CG2 prologue");
    const AsmRecord* sub = findRecord(m, "sub esp, 32");
    ctx.checkTrue(sub && sub->comment == "allocate c, r, u, %t0, %t1 and %t2", "CG2: allocation comment");
    // Field stores and loads by field type at EBP_OFFSET + slotOffset
    checkSequence(ctx, m, {"mov eax, -7", "mov word [ebp - 12], ax"}, "CG2 int16 field store");
    checkSequence(ctx, m, {"mov eax, 107", "mov byte [ebp - 16], al"}, "CG2 char field store");
    checkSequence(ctx, m, {"movzx eax, byte [ebp - 16]", "mov dword [ebp - 24], eax", "mov eax, dword [ebp - 24]",
                           "mov byte [ebp - 4], al"}, "CG2 char field load into char local");
    checkSequence(ctx, m, {"mov eax, 9", "mov word [ebp - 20], ax"}, "CG2 uint16 local store");
    checkSequence(ctx, m, {"movsx eax, word [ebp - 12]", "mov dword [ebp - 28], eax"}, "CG2 int16 field load");
    // Section 4.1 Phase 4 fields
    const SymbolTable& t = cg.getLayout();
    if (t.structs.size() == 1 && t.structs[0].fields.size() == 3) {
        ctx.checkEqual(t.structs[0].totalSlotBytes, 12, "CG2: totalSlotBytes");
        ctx.checkEqual(t.structs[0].fields[1].slotOffset, 4, "CG2: slotOffset");
        ctx.checkEqual(t.structs[0].fields[1].byteSize, 2, "CG2: field byteSize");
    }
}

// CG3: arithmetic and division templates for every integer type (Sections 3.4 rule 3, 5.6-A6)
void testCG3_Arithmetic(TestContext& ctx) {
    const char* src =
        "fn int32 ops32 ( int32 a , int32 b ) shro\n"
        "    int32 r\n"
        "    r medalo a + b\n"
        "    r medalo r - a\n"
        "    r medalo r * b\n"
        "    r medalo r / b\n"
        "    wapis r\n"
        "khtm\n"
        "fn int16 ops16 ( int16 a , int16 b ) shro\n"
        "    int16 r\n"
        "    r medalo a * b\n"
        "    r medalo r / b\n"
        "    wapis r\n"
        "khtm\n"
        "fn uint16 opsu16 ( uint16 a , uint16 b ) shro\n"
        "    uint16 r\n"
        "    r medalo a + b\n"
        "    r medalo r / b\n"
        "    wapis r\n"
        "khtm\n"
        "fn uint32 opsu32 ( uint32 a ) shro\n"
        "    wapis a / 3\n"
        "khtm\n";
    const AsmModule m = compile(ctx, src, "cg3_arith");
    ctx.checkEqual(frameOf(m, "ops32"), 20, "CG3: ops32 frame (r + 4 temporaries)");
    ctx.checkEqual(frameOf(m, "ops16"), 12, "CG3: ops16 frame");
    ctx.checkEqual(frameOf(m, "opsu16"), 12, "CG3: opsu16 frame");
    ctx.checkEqual(frameOf(m, "opsu32"), 4, "CG3: opsu32 frame");
    const MemSymInfo* b16 = symNamed(m, "ops16", "b");
    ctx.checkTrue(b16 && b16->archByteSize == 2 && b16->ebpOffset == 12, "CG3: int16 parameter b is 2 bytes at +12");
    checkSequence(ctx, m, {"mov eax, dword [ebp + 8]", "mov ecx, dword [ebp + 12]", "add eax, ecx",
                           "mov dword [ebp - 8], eax", "mov eax, dword [ebp - 8]", "mov dword [ebp - 4], eax"},
                  "CG3 int32 add + assign");
    checkSequence(ctx, m, {"mov eax, dword [ebp - 4]", "mov ecx, dword [ebp + 8]", "sub eax, ecx",
                           "mov dword [ebp - 12], eax"}, "CG3 int32 sub");
    checkSequence(ctx, m, {"imul eax, ecx", "mov dword [ebp - 16], eax"}, "CG3 int32 mul");
    checkSequence(ctx, m, {"mov eax, dword [ebp - 4]", "mov ecx, dword [ebp + 12]", "cdq", "idiv ecx",
                           "mov dword [ebp - 20], eax"}, "CG3 int32 div");
    checkSequence(ctx, m, {"movsx eax, word [ebp + 8]", "movsx ecx, word [ebp + 12]", "imul ax, cx", "cwde",
                           "mov dword [ebp - 8], eax", "mov eax, dword [ebp - 8]", "mov word [ebp - 4], ax"},
                  "CG3 int16 mul + assign");
    checkSequence(ctx, m, {"movsx eax, word [ebp - 4]", "movsx ecx, word [ebp + 12]", "cwd", "idiv cx", "cwde",
                           "mov dword [ebp - 12], eax"}, "CG3 int16 div");
    checkSequence(ctx, m, {"movsx eax, word [ebp - 4]", "mov esp, ebp", "pop ebp", "ret"}, "CG3 int16 return");
    checkSequence(ctx, m, {"movzx eax, word [ebp + 8]", "movzx ecx, word [ebp + 12]", "add ax, cx", "movzx eax, ax"},
                  "CG3 uint16 add");
    checkSequence(ctx, m, {"xor dx, dx", "div cx", "movzx eax, ax"}, "CG3 uint16 div");
    checkSequence(ctx, m, {"mov eax, dword [ebp + 8]", "mov ecx, 3", "xor edx, edx", "div ecx",
                           "mov dword [ebp - 4], eax", "mov eax, dword [ebp - 4]", "mov esp, ebp"},
                  "CG3 uint32 div + return");
    const AsmRecord* cwd = findRecord(m, "cwd");
    ctx.checkTrue(cwd && cwd->dataType == "int16", "CG3: division records carry DATA_TYPE int16");
}

// CG4: comparisons (signed / unsigned / char), JMP_FALSE, labels, jumps
void testCG4_ComparisonsAndControlFlow(TestContext& ctx) {
    const char* src =
        "fn int32 cmps ( int32 a , uint32 b , char c ) shro\n"
        "    int32 r\n"
        "    r medalo 0\n"
        "    agar ( a < 0 ) shro\n"
        "        r medalo 1\n"
        "    khtm magar shro\n"
        "        r medalo 2\n"
        "    khtm\n"
        "    agar ( b >= 10 ) shro\n"
        "        r medalo 3\n"
        "    khtm\n"
        "    jabtak ( c != 'x' ) shro\n"
        "        r medalo r + 1\n"
        "    khtm\n"
        "    jabtak ( r ) shro\n"
        "        r medalo r - 1\n"
        "    khtm\n"
        "    wapis r\n"
        "khtm\n";
    const AsmModule m = compile(ctx, src, "cg4_flow");
    checkSequence(ctx, m, {"mov eax, dword [ebp + 8]", "mov ecx, 0", "cmp eax, ecx", "setl al", "movzx eax, al",
                           "mov dword [ebp - 8], eax", "mov eax, dword [ebp - 8]", "cmp eax, 0", "je L_ELSE_1"},
                  "CG4 signed < with JMP_FALSE");
    checkSequence(ctx, m, {"jmp L_ENDIF_1", "L_ELSE_1:"}, "CG4 skip magar block");
    checkSequence(ctx, m, {"mov eax, dword [ebp + 12]", "mov ecx, 10", "cmp eax, ecx", "setae al"},
                  "CG4 unsigned >=");
    checkSequence(ctx, m, {"L_WHILE_3:", "movzx eax, byte [ebp + 16]", "mov ecx, 120", "cmp eax, ecx", "setne al"},
                  "CG4 char != at loop head");
    checkSequence(ctx, m, {"jmp L_WHILE_3", "L_ENDWHILE_3:"}, "CG4 loop back edge");
    checkSequence(ctx, m, {"L_WHILE_4:", "mov eax, dword [ebp - 4]", "cmp eax, 0", "je L_ENDWHILE_4"},
                  "CG4 integer condition");
    const AsmRecord* boolJe = findRecord(m, "je L_ELSE_1");
    const AsmRecord* intJe = findRecord(m, "je L_ENDWHILE_4");
    ctx.checkTrue(boolJe && boolJe->dataType == "@NONE", "CG4: BOOL_COND branch records have DATA_TYPE @NONE");
    ctx.checkTrue(intJe && intJe->dataType == "int32", "CG4: integer branch records carry int32");
    const AsmRecord* lbl = findRecord(m, "L_ENDIF_2:");
    ctx.checkTrue(lbl && lbl->recKind == "LBL" && lbl->field2 == "BRANCH_TARGET" && lbl->field3 == "cmps",
                  "CG4: branch label belongs to cmps");
    const AsmRecord* setae = findRecord(m, "setae al");
    ctx.checkTrue(setae && setae->dataType == "uint32" && setae->comment == "set al if b >= 10",
                  "CG4: comparison records carry the operand type");
}

// CG5: cdecl calls — right-to-left pushes, caller cleanup, khali functions, unused results
void testCG5_Calls(TestContext& ctx) {
    const char* src =
        "fn khali note ( int16 x , char y ) shro\n"
        "    wapis khali\n"
        "khtm\n"
        "fn int32 seven ( ) shro\n"
        "    wapis 7\n"
        "khtm\n"
        "fn int32 main ( ) shro\n"
        "    int32 v\n"
        "    note ( 0 - 5 , 'q' )\n"
        "    v medalo seven ( )\n"
        "    seven ( )\n"
        "    wapis v\n"
        "khtm\n";
    const AsmModule m = compile(ctx, src, "cg5_calls");
    ctx.checkEqual(frameOf(m, "note"), 0, "CG5: khali function without locals has frame 0");
    checkSequence(ctx, m, {"note:", "push ebp", "mov ebp, esp", "mov esp, ebp", "pop ebp", "ret"},
                  "CG5 no sub esp for an empty frame");
    const MemSymInfo* y = symNamed(m, "note", "y");
    ctx.checkTrue(y && y->archByteSize == 1 && y->ebpOffset == 12, "CG5: char parameter y at +12");
    checkSequence(ctx, m, {"mov eax, 113", "push eax", "mov eax, -5", "push eax", "call note", "add esp, 8",
                           "call seven", "mov dword [ebp - 8], eax", "mov eax, dword [ebp - 8]",
                           "mov dword [ebp - 4], eax", "call seven", "mov dword [ebp - 12], eax"},
                  "CG5 pushes right-to-left, cleanup, results");
    ctx.checkEqual(countText(m, "add esp"), static_cast<std::size_t>(1), "CG5: no 'add esp, 0' for P = 0");
    checkSequence(ctx, m, {"mov eax, 7", "mov esp, ebp"}, "CG5 return literal");
    const AsmRecord* lit = findRecord(m, "mov eax, 7");
    ctx.checkTrue(lit && lit->comment == "return literal 7", "CG5: return-literal comment");
    const AsmRecord* callNote = findRecord(m, "call note");
    const AsmRecord* callSeven = findRecord(m, "call seven");
    ctx.checkTrue(callNote && callNote->dataType == "khali", "CG5: call of a khali function has DATA_TYPE khali");
    ctx.checkTrue(callSeven && callSeven->dataType == "int32", "CG5: call carries the callee return type");
    ctx.checkTrue(countText(m, "extern") == 0, "CG5: no EXTERN for local functions");
    std::size_t khaliRet = 0;
    for (const AsmRecord& r : m.records) {
        khaliRet += (r.nasmText == "ret" && r.dataType == "khali") ? 1 : 0;
    }
    ctx.checkEqual(khaliRet, static_cast<std::size_t>(1), "CG5: RET_VOID's ret has DATA_TYPE khali");
}

// CG6: two-file program — EXTERN for the imported function, imported struct layout
void testCG6_MultiFile(TestContext& ctx) {
    const AsmModule lib = compile(ctx, readFixture(ctx, "tests/fixtures/multi_lib.citu"), "multi_lib");
    const AsmModule app = compile(ctx, readFixture(ctx, "tests/fixtures/multi_app.citu"), "multi_app",
                                  {kDir + "/multi_lib.sym"});
    ctx.checkEqual(countText(lib, "extern"), static_cast<std::size_t>(0), "CG6: multi_lib imports nothing");
    ctx.checkTrue(findRecord(lib, "global manhattan") != nullptr, "CG6: multi_lib exports manhattan");
    const AsmRecord* ext = findRecord(app, "extern manhattan");
    ctx.checkTrue(ext && ext->recKind == "DIR" && ext->field1 == "EXTERN", "CG6: multi_app declares extern manhattan");
    ctx.checkTrue(findRecord(app, "global manhattan") == nullptr, "CG6: imported function is not exported");
    checkSequence(ctx, app, {"push eax", "mov eax, dword [ebp - 12]", "push eax", "call manhattan", "add esp, 8",
                             "mov dword [ebp - 20], eax"}, "CG6 external call");
    ctx.checkTrue(!app.memStructs.empty() && app.memStructs[0].fieldLayout == "x:0:4,y:4:4",
                  "CG6: imported struct Point has its @MEM_STRUCT layout");
    ctx.checkEqual(app.memFuncs.size(), static_cast<std::size_t>(1), "CG6: only main has a frame in multi_app");
}

// CG7: every example program and fixture, validated through AsmReader
void testCG7_AllSamples(TestContext& ctx) {
    struct Sample { const char* path; const char* stem; std::size_t records; };
    const std::vector<Sample> samples = {
        {"examples/prog1_geometry.citu", "prog1_geometry", 94},
        {"examples/prog2_payroll.citu", "prog2_payroll", 119},
        {"examples/prog3_grades.citu", "prog3_grades", 116},
        {"tests/fixtures/min_return.citu", "min_return", 9},
        {"tests/fixtures/audit_module.citu", "audit_module", 25}
    };
    for (const Sample& s : samples) {
        const AsmModule m = compile(ctx, readFixture(ctx, s.path), s.stem);
        ctx.checkEqual(m.records.size(), s.records, std::string(s.stem) + ": record count");
        std::size_t globals = 0;
        for (const AsmRecord& r : m.records) {
            globals += (r.recKind == "DIR" && r.field1 == "GLOBAL") ? 1 : 0;
        }
        ctx.checkEqual(globals, m.memFuncs.size(), std::string(s.stem) + ": one GLOBAL per defined function");
    }
    const AsmModule min = compile(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    checkSequence(ctx, min, {"section .text", "global main", "main:", "push ebp", "mov ebp, esp", "mov eax, 0",
                             "mov esp, ebp", "pop ebp", "ret"}, "CG7 min_return");
}

// CG8: missing and inconsistent inputs, writeAsm without generate, instance reuse
void testCG8_FailuresAndReuse(TestContext& ctx) {
    const Unit half = pipeline(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    const Unit min = pipeline(ctx, readFixture(ctx, "tests/fixtures/min_return.citu"), "min_return");
    const std::string src = readFixture(ctx, "tests/fixtures/min_return.citu");
    const Unit twinA = pipeline(ctx, src, "twinA");
    const Unit twinB = pipeline(ctx, src, "twinB");
    if (!half.ok || !min.ok || !twinA.ok || !twinB.ok) {
        return;
    }
    auto expectFail = [&](const std::string& ir, const std::string& sym, const std::string& label) {
        CodeGen1 cg;
        ctx.checkTrue(!cg.generate(ir, sym), label + ": generate must fail");
        ctx.checkTrue(cg.hasError() && !cg.getErrorMessage().empty(), label + ": diagnostic recorded");
        const std::string code = cg.getErrorCode();
        ctx.checkTrue(cg.getModule().records.empty() && cg.getLayout().symbols.empty(), label + ": no partial state");
        ctx.checkTrue(!cg.writeAsm(kDir + "/never.cg1.asm"), label + ": writeAsm refused after failure");
        ctx.checkTrue(!fileExists(kDir + "/never.cg1.asm"), label + ": no file written");
        return code;
    };
    ctx.checkEqual(expectFail(kDir + "/absent.ir", half.sym, "CG8_missing_ir"), std::string(""),
                   "CG8: missing .ir is an OS I/O error");
    ctx.checkEqual(expectFail(half.ir, kDir + "/absent.sym", "CG8_missing_sym"), std::string(""),
                   "CG8: missing .sym is an OS I/O error");
    const std::string wrongSym = expectFail(half.ir, min.sym, "CG8_sym_of_other_module");
    ctx.checkEqual(wrongSym, kInv, "CG8: .ir operands do not match another module's .sym");
    ctx.checkEqual(expectFail(twinA.ir, twinB.sym, "CG8_source_mismatch"), kInv, "CG8: .ir/.sym @SOURCE differ");
    std::string irText;
    ctx.checkTrue(loadFileBinary(half.ir, irText), "CG8: read .ir");
    const std::string badIr = kDir + "/bad_count.ir";
    ctx.checkTrue(writeRawFileBinary(badIr, mutate(ctx, irText, "@TOTAL_IR_INSTRS | 5", "@TOTAL_IR_INSTRS | 6", "CG8")),
                  "CG8: write malformed .ir");
    ctx.checkEqual(expectFail(badIr, half.sym, "CG8_malformed_ir"), std::string("FATAL_IO_COUNT_MISMATCH"),
                   "CG8: IrReader error propagated");
    std::remove(badIr.c_str());

    CodeGen1 fresh;
    ctx.checkTrue(!fresh.writeAsm(kDir + "/never.cg1.asm"), "CG8: writeAsm without generate refused");

    CodeGen1 cg;
    ctx.checkTrue(cg.generate(min.ir, min.sym), "CG8: first generate");
    ctx.checkTrue(!cg.generate(half.ir, min.sym), "CG8: failing generate");
    ctx.checkTrue(cg.getModule().records.empty(), "CG8: failure clears the module");
    ctx.checkTrue(cg.generate(half.ir, half.sym), "CG8: recovery generate (" + cg.getErrorMessage() + ")");
    ctx.checkTrue(!cg.hasError() && cg.getErrorCode().empty() && cg.getErrorMessage().empty(), "CG8: error state reset");
    ctx.checkTrue(!cg.writeAsm(kDir + "/no_such_dir/x.cg1.asm"), "CG8: write into a missing directory fails");
    ctx.checkEqual(cg.getErrorCode(), std::string(""), "CG8: OS write failure has empty code");
    ctx.checkTrue(cg.writeAsm(half.cg1), "CG8: the generated module can still be written");
    std::string produced;
    std::string golden;
    ctx.checkTrue(loadFileBinary(half.cg1, produced) && loadFileBinary("tests/golden/computeHalf.cg1.asm", golden) &&
                  produced == stripCR(golden), "CG8: reused instance reproduces computeHalf.cg1.asm byte-for-byte");
    ctx.checkTrue(cg.generate(half.ir, half.sym), "CG8: regenerate");
    ctx.checkEqual(cg.getModule().records.size(), static_cast<std::size_t>(17), "CG8: no accumulated records");
    ctx.checkEqual(cg.getModule().memTemps.size(), static_cast<std::size_t>(1), "CG8: no accumulated @MEM_TEMP");
}

} // namespace

int main() {
    ICC_CG_MKDIR("build");
    ICC_CG_MKDIR(kDir.c_str());
    return runSuite("ICC Phase 4 (Stage 4C) CodeGen 1 Test Suite", {
        {"CG1_ComputeHalf_Golden_Byte_For_Byte", testCG1_ComputeHalfGolden},
        {"CG2_Memory_Map_And_Phase4_Layout", testCG2_MemoryMap},
        {"CG3_Arithmetic_And_Division_By_Type", testCG3_Arithmetic},
        {"CG4_Comparisons_Branches_And_Loops", testCG4_ComparisonsAndControlFlow},
        {"CG5_Cdecl_Calls_And_Khali_Functions", testCG5_Calls},
        {"CG6_Multi_File_Extern_And_Imported_Struct", testCG6_MultiFile},
        {"CG7_All_Samples_Validated_By_AsmReader", testCG7_AllSamples},
        {"CG8_Failures_And_Instance_Reuse", testCG8_FailuresAndReuse}
    });
}
