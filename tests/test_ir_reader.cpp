// Phase 4 Stage 4A: IrReader test suite (Specification v1.4, Sections 4.1, 5.1 & 5.5).
// Run from the repository root (reads tests/golden/ and tests/fixtures/, writes build/test_ir/).

#include <cstdio>
#include <string>
#include <vector>

#include "ir.h"
#include "ir_reader.h"
#include "ir_schema.h"
#include "ir_test_support.h"
#include "ir_writer.h"
#include "sym_test_support.h"

using namespace symtest;
using namespace irtest;

namespace {

const std::string kFmt = "FATAL_IO_FORMAT_MISMATCH";
const std::string kCnt = "FATAL_IO_COUNT_MISMATCH";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";
const std::string kEsc = "FATAL_IO_MALFORMED_ESCAPE";
const std::string kEnd = "FATAL_IO_MISSING_END_FILE";

std::string outPath(const std::string& name) {
    return scratchDir() + "/" + name;
}

std::string golden(TestContext& ctx, const std::string& name) {
    std::string s;
    ctx.checkTrue(loadFileBinary("tests/golden/" + name, s), "tests/golden/" + name + " readable (run from repo root)");
    return s;
}

std::string richText(TestContext& ctx) {
    const std::string path = outPath("ir_rich_src.ir");
    IrWriter w;
    ctx.checkTrue(w.write(path, "ICC_IR", "rich.citu", richIr()), "rich fixture written (" + w.getErrorMessage() + ")");
    std::string s;
    ctx.checkTrue(loadFileBinary(path, s), "rich fixture readable");
    std::remove(path.c_str());
    return s;
}

void expectReaderError(TestContext& ctx, const std::string& text, const std::string& code, const std::string& label,
                       const ir_schema::Context& c = ir_schema::Context()) {
    const std::string path = outPath("ir_bad.ir");
    ctx.checkTrue(writeRawFileBinary(path, text), label + ": write fixture");
    IrReader r;
    ctx.checkTrue(!r.read(path, c), label + ": IrReader must reject");
    ctx.checkTrue(r.hasError(), label + ": hasError true");
    ctx.checkEqual(r.getErrorCode(), code, label + ": errorCode (" + r.getErrorMessage() + ")");
    ctx.checkTrue(!r.getErrorMessage().empty(), label + ": non-empty message");
    ctx.checkTrue(r.getInstructions().empty() && r.getSourceFilename().empty() && r.getFormatTag().empty(),
                  label + ": failed read clears all state");
    std::remove(path.c_str());
}

// IR1: the three Section 5.5 golden files, also against the real Phase 3 .sym/.ast
void testIR1_GoldenFiles(TestContext& ctx) {
    const ModuleContext half = buildModule(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    const ModuleContext audit = buildModule(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    struct G { const char* file; const char* tag; const char* source; std::vector<IRInstruction> prog; const ModuleContext* m; };
    const G files[3] = {
        {"computeHalf.ir", "ICC_IR", "computeHalf.citu", computeHalfIr(), &half},
        {"audit_module.ir", "ICC_IR", "audit_module.citu", auditIr(), &audit},
        {"audit_module.opt1.ir", "ICC_OPT1_IR", "audit_module.citu", auditOpt1Ir(), &audit}
    };
    for (const G& g : files) {
        IrReader r;
        const std::string path = std::string("tests/golden/") + g.file;
        ctx.checkTrue(r.read(path), std::string(g.file) + ": accepted (" + r.getErrorMessage() + ")");
        ctx.checkEqual(r.getFormatTag(), std::string(g.tag), std::string(g.file) + ": format tag");
        ctx.checkEqual(r.getSourceFilename(), std::string(g.source), std::string(g.file) + ": @SOURCE");
        checkProgramsEqual(ctx, r.getInstructions(), g.prog, g.file);
        // Rules 4 and 6: the spec's sym:/AST_NODE_ID operands agree with what Phase 3 produces
        if (g.m->ok) {
            ctx.checkTrue(r.read(path, g.m->context()),
                          std::string(g.file) + ": consistent with the Phase 3 .sym and .ast (" + r.getErrorMessage() + ")");
        }
    }
}

// IR2: writer -> reader -> writer round trip
void testIR2_RoundTrip(TestContext& ctx) {
    const ModuleContext m = buildModule(ctx, richSource(), "rich");
    const std::string a = outPath("ir2_a.ir");
    const std::string b = outPath("ir2_b.ir");
    IrWriter w;
    ctx.checkTrue(w.write(a, "ICC_IR", "rich.citu", richIr(), m.ok ? m.context() : ir_schema::Context()), "IR2: write");
    IrReader r;
    ctx.checkTrue(r.read(a, m.ok ? m.context() : ir_schema::Context()), "IR2: read (" + r.getErrorMessage() + ")");
    checkProgramsEqual(ctx, r.getInstructions(), richIr(), "IR2");
    ctx.checkTrue(w.write(b, r.getFormatTag(), r.getSourceFilename(), r.getInstructions()), "IR2: re-write");
    std::string x;
    std::string y;
    ctx.checkTrue(loadFileBinary(a, x) && loadFileBinary(b, y), "IR2: readable");
    ctx.checkEqual(y, x, "IR2: write(read(write(P))) is byte-identical");
    std::remove(a.c_str());
    std::remove(b.c_str());
}

// IR3: tolerated variations (CRLF, comment and blank lines, @NONE source)
void testIR3_ToleratedVariations(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.ir");
    std::string crlf;
    for (char c : g) {
        if (c == '\n') {
            crlf += "\r\n";
        } else {
            crlf.push_back(c);
        }
    }
    const std::string path = outPath("ir3.ir");
    IrReader r;
    ctx.checkTrue(writeRawFileBinary(path, crlf) && r.read(path), "IR3: CRLF accepted (" + r.getErrorMessage() + ")");
    ctx.checkTrue(writeRawFileBinary(path, "# leading\n\n" + g + "\n# trailing comment\n") && r.read(path),
                  "IR3: comments and blank lines uncounted (" + r.getErrorMessage() + ")");
    ctx.checkTrue(writeRawFileBinary(path, mutate(ctx, g, "@SOURCE | computeHalf.citu", "@SOURCE | @NONE", "IR3")) &&
                  r.read(path), "IR3: @SOURCE @NONE accepted");
    ctx.checkEqual(r.getSourceFilename(), std::string(""), "IR3: @NONE source decodes to empty");
    std::remove(path.c_str());
}

// IR4: header, footer and record framing
void testIR4_FormatErrors(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.ir");
    {
        IrReader r;
        ctx.checkTrue(!r.read(outPath("no_such_file.ir")), "IR4: missing file fails");
        ctx.checkEqual(r.getErrorCode(), std::string(""), "IR4: OS error has no FATAL_IO code");
        ctx.checkTrue(r.getErrorMessage().find("OS I/O error") != std::string::npos, "IR4: OS error message");
    }
    expectReaderError(ctx, "", kFmt, "IR4_empty_file");
    expectReaderError(ctx, std::string("\xEF\xBB\xBF", 3) + g, kFmt, "IR4_bom");
    expectReaderError(ctx, mutate(ctx, g, "ICC_IR", "ICC_AST", "IR4"), kFmt, "IR4_wrong_tag");
    expectReaderError(ctx, mutate(ctx, g, "ICC_IR", "ICC_CG1_ASM", "IR4"), kFmt, "IR4_asm_tag");
    expectReaderError(ctx, mutate(ctx, g, "| v1.0", "| v2.0", "IR4"), kFmt, "IR4_wrong_version");
    expectReaderError(ctx, mutate(ctx, g, "@SOURCE | computeHalf.citu\n", "", "IR4"), kFmt, "IR4_missing_source");
    expectReaderError(ctx, mutate(ctx, g, "@SOURCE | computeHalf.citu", "@SOURCE | ", "IR4"), kFmt, "IR4_empty_source");
    expectReaderError(ctx, mutate(ctx, g, "@TOTAL_IR_INSTRS | 5\n", "", "IR4"), kFmt, "IR4_missing_total");
    expectReaderError(ctx, mutate(ctx, g, "@TOTAL_IR_INSTRS | 5", "@TOTAL_IR_INSTRS | five", "IR4"), kFmt, "IR4_total_not_numeric");
    expectReaderError(ctx, mutate(ctx, g, "@TOTAL_IR_INSTRS | 5", "@TOTAL_NODES | 5", "IR4"), kFmt, "IR4_wrong_count_key");
    expectReaderError(ctx, mutate(ctx, g, "@TOTAL_IR_INSTRS | 5", "@TOTAL_IR_INSTRS | 0", "IR4"), kInv, "IR4_total_zero");
    expectReaderError(ctx, mutate(ctx, g, "| 9 | base / 2", "| 9", "IR4"), kFmt, "IR4_seven_fields");
    expectReaderError(ctx, mutate(ctx, g, "| 9 | base / 2", "| 9 | base / 2 | extra", "IR4"), kFmt, "IR4_nine_fields");
    expectReaderError(ctx, mutate(ctx, g, "1 | DIV |", "one | DIV |", "IR4"), kFmt, "IR4_non_numeric_id");
    expectReaderError(ctx, mutate(ctx, g, "| lit:2 | 9 |", "| lit:2 | n9 |", "IR4"), kFmt, "IR4_non_numeric_ast_node");
    expectReaderError(ctx, mutate(ctx, g, "| sym:0:base |", "| sym:0:base,x |", "IR4"), kFmt, "IR4_class_b_comma");
    expectReaderError(ctx, mutate(ctx, g, "| DIV | uint32 |", "|  DIV | uint32 |", "IR4"), kFmt, "IR4_extra_padding");
    expectReaderError(ctx, mutate(ctx, g, "| 9 | base / 2", "| 9 | ", "IR4"), kFmt, "IR4_empty_comment");
    expectReaderError(ctx, mutate(ctx, g, "@END_FILE\n", "", "IR4"), kEnd, "IR4_missing_end_file");
    expectReaderError(ctx, g + "5 | LABEL | @NONE | lbl:X | @NONE | @NONE | -1 | x\n", kFmt, "IR4_data_after_end");
}

// IR5: @TOTAL_IR_INSTRS accounting
void testIR5_CountErrors(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.ir");
    expectReaderError(ctx, mutate(ctx, g, "@TOTAL_IR_INSTRS | 5", "@TOTAL_IR_INSTRS | 6", "IR5"), kCnt, "IR5_too_few_records");
    expectReaderError(ctx, mutate(ctx, g, "@TOTAL_IR_INSTRS | 5", "@TOTAL_IR_INSTRS | 4", "IR5"), kCnt, "IR5_too_many_records");
}

// IR6: Class A escaping in @SOURCE and COMMENT
void testIR6_EscapeErrors(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.ir");
    expectReaderError(ctx, mutate(ctx, g, "| 9 | base / 2", "| 9 | base %2f 2", "IR6"), kEsc, "IR6_bad_escape_in_comment");
    expectReaderError(ctx, mutate(ctx, g, "| 9 | base / 2", "| 9 | base / 2%", "IR6"), kEsc, "IR6_truncated_escape");
    expectReaderError(ctx, mutate(ctx, g, "@SOURCE | computeHalf.citu", "@SOURCE | compute%7cHalf.citu", "IR6"), kEsc,
                      "IR6_lowercase_hex_in_source");
    // Section 5.5 audit_module.ir instruction 2 serializes its COMMENT as
    // "jump if %25t0 is false" (Section 5.1 Class A). The corrected golden file decodes
    // to "jump if %t0 is false"; the unescaped raw-percent form is a malformed escape.
    const std::string a = golden(ctx, "audit_module.ir");
    {
        const std::string path = outPath("ir6_audit.ir");
        IrReader r;
        ctx.checkTrue(writeRawFileBinary(path, a) && r.read(path), "IR6: corrected audit_module.ir accepted (" +
                      r.getErrorMessage() + ")");
        if (r.getInstructions().size() == 8) {
            ctx.checkEqual(r.getInstructions()[2].comment, std::string("jump if %t0 is false"),
                           "IR6: '%25t0' decodes to '%t0'");
        }
        std::remove(path.c_str());
    }
    expectReaderError(ctx, mutate(ctx, a, "jump if %25t0 is false", "jump if %t0 is false", "IR6"), kEsc,
                      "IR6_raw_percent_rejected");
    // A correctly escaped comment decodes
    const std::string path = outPath("ir6_ok.ir");
    IrReader r;
    ctx.checkTrue(writeRawFileBinary(path, mutate(ctx, g, "| 9 | base / 2", "| 9 | a%7Cb%25c%0Ad", "IR6")) && r.read(path),
                  "IR6: escaped comment accepted (" + r.getErrorMessage() + ")");
    if (r.getInstructions().size() == 5) {
        ctx.checkEqual(r.getInstructions()[1].comment, std::string("a|b%c\nd"), "IR6: comment decoded in one pass");
    }
    std::remove(path.c_str());
}

// IR7: opcode table and Rules 1-5 detected in files
void testIR7_Invariants(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.ir");
    const std::string a = golden(ctx, "audit_module.ir");
    const std::string rich = richText(ctx);

    expectReaderError(ctx, mutate(ctx, g, "1 | DIV |", "2 | DIV |", "IR7"), kInv, "IR7_id_not_sequential");
    expectReaderError(ctx, mutate(ctx, g, "| DIV |", "| MOD |", "IR7"), kInv, "IR7_unknown_opcode");
    expectReaderError(ctx, mutate(ctx, g, "1 | DIV | uint32", "1 | DIV | char", "IR7"), kInv, "IR7_div_on_char");
    expectReaderError(ctx, mutate(ctx, g, "| %t0 | sym:0:base |", "| sym:1:res | sym:0:base |", "IR7"), kInv, "IR7_div_dest_not_temp");
    expectReaderError(ctx, mutate(ctx, g, "| lit:2 |", "| lit:two |", "IR7"), kInv, "IR7_bad_literal");
    expectReaderError(ctx, mutate(ctx, g, "| 9 | base / 2", "| -2 | base / 2", "IR7"), kInv, "IR7_ast_node_below_minus_one");
    // Rule 1
    expectReaderError(ctx, mutate(ctx, g, "4 | FUNC_END | uint32 | fn:computeHalf", "4 | FUNC_END | uint32 | fn:other", "IR7"),
                      kInv, "IR7_func_end_mismatch");
    expectReaderError(ctx, mutate(ctx, rich, "3 | FUNC_END | int32 | fn:add | @NONE | @NONE | -1 | end fn add",
                                  "3 | RET | int32 | @NONE | %t0 | @NONE | -1 | twice", "IR7"),
                      kInv, "IR7_nested_func_begin");
    // Rule 2
    expectReaderError(ctx, mutate(ctx, g, "| ASSIGN | uint32 | sym:1:res | %t0 |", "| ASSIGN | uint32 | sym:1:res | %t1 |", "IR7"),
                      kInv, "IR7_temp_used_before_definition");
    expectReaderError(ctx, mutate(ctx, g, "1 | DIV | uint32 | %t0 |", "1 | DIV | uint32 | %t3 |", "IR7"), kInv,
                      "IR7_temp_numbering_gap_in_icc_ir");
    {
        // the same gap is legal in ICC_OPT1_IR (Optimizer 1 may delete temporaries)
        std::string opt = mutate(ctx, g, "ICC_IR", "ICC_OPT1_IR", "IR7");
        opt = mutate(ctx, opt, "1 | DIV | uint32 | %t0 |", "1 | DIV | uint32 | %t3 |", "IR7");
        opt = mutate(ctx, opt, "| sym:1:res | %t0 |", "| sym:1:res | %t3 |", "IR7");
        const std::string path = outPath("ir7_opt.ir");
        IrReader r;
        ctx.checkTrue(writeRawFileBinary(path, opt) && r.read(path), "IR7: ICC_OPT1_IR accepts a temporary gap (" +
                      r.getErrorMessage() + ")");
        std::remove(path.c_str());
    }
    expectReaderError(ctx, mutate(ctx, rich, "12 | FIELD_LOAD | int32 | %t1 |", "12 | FIELD_LOAD | int32 | %t0 |", "IR7"),
                      kInv, "IR7_temp_redefined");
    // Rule 3
    expectReaderError(ctx, mutate(ctx, a, "5 | LABEL | @NONE | lbl:L_ENDIF_1", "5 | LABEL | @NONE | lbl:L_ENDIF_9", "IR7"),
                      kInv, "IR7_jump_target_missing");
    expectReaderError(ctx, mutate(ctx, rich, "18 | LABEL | @NONE | lbl:L_WHILE_2", "18 | LABEL | @NONE | lbl:L_ENDIF_1", "IR7"),
                      kInv, "IR7_duplicate_label");
    // Rule 4
    expectReaderError(ctx, mutate(ctx, rich, "| fn:add | argc:2 |", "| fn:add | argc:3 |", "IR7"), kInv, "IR7_param_count");
    expectReaderError(ctx, mutate(ctx, rich, "| lit:7 | argc:0 |", "| lit:7 | argc:1 |", "IR7"), kInv, "IR7_param_index");
    expectReaderError(ctx, mutate(ctx, rich, "| fn:noop | argc:1 |", "| fn:noop | argc:0 |", "IR7"), kInv, "IR7_orphan_param");
    // Rule 5
    expectReaderError(ctx, mutate(ctx, g, "3 | RET | uint32 |", "3 | RET | int32 |", "IR7"), kInv, "IR7_ret_type_mismatch");
    expectReaderError(ctx, mutate(ctx, a, "6 | RET_VOID | khali | @NONE | @NONE | @NONE | 19 | wapis khali",
                                  "6 | LABEL | @NONE | lbl:L_X | @NONE | @NONE | 19 | not a return", "IR7"),
                      kInv, "IR7_missing_return_before_func_end");
    expectReaderError(ctx, mutate(ctx, a, "6 | RET_VOID | khali | @NONE | @NONE | @NONE |",
                                  "6 | RET | int32 | @NONE | lit:0 | @NONE |", "IR7"), kInv, "IR7_ret_in_khali_function");
}

// IR8: Rules 4 and 6 need the module's .sym and .ast (read from Phase 3 output on disk)
void testIR8_CrossFileContext(TestContext& ctx) {
    const ModuleContext half = buildModule(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    const ModuleContext audit = buildModule(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    const ModuleContext rich = buildModule(ctx, richSource(), "rich");
    if (!half.ok || !audit.ok || !rich.ok) {
        return;
    }
    const std::string g = golden(ctx, "computeHalf.ir");
    // The right IR against the wrong module's .sym
    expectReaderError(ctx, g, kInv, "IR8_sym_of_another_module", audit.context());
    // AST_NODE_ID beyond @TOTAL_NODES of the .ast
    ir_schema::Context small = half.context();
    small.totalAstNodes = 10;
    expectReaderError(ctx, g, kInv, "IR8_ast_node_out_of_range", small);
    expectReaderError(ctx, mutate(ctx, g, "| sym:0:base |", "| sym:0:bass |", "IR8"), kInv, "IR8_sym_name_mismatch",
                      half.context());
    const std::string text = richText(ctx);
    expectReaderError(ctx, mutate(ctx, text, "| field:0:Box:0:w | %t0 |", "| field:0:Box:1:c | %t0 |", "IR8"), kInv,
                      "IR8_field_store_type_vs_field", rich.context());
    expectReaderError(ctx, mutate(ctx, text, "| fn:add | argc:2 |", "| fn:nope | argc:2 |", "IR8"), kInv,
                      "IR8_unknown_callee", rich.context());
    expectReaderError(ctx, mutate(ctx, text, "15 | PARAM | int16 |", "15 | PARAM | uint16 |", "IR8"), kInv,
                      "IR8_param_type_vs_signature", rich.context());
    // Without the context the same files are accepted (intra-file rules only)
    const std::string path = outPath("ir8_noctx.ir");
    IrReader r;
    ctx.checkTrue(writeRawFileBinary(path, g) && r.read(path), "IR8: no context, intra-file rules only");
    std::remove(path.c_str());
}

// IR9: instance reuse across success and failure
void testIR9_Reuse(TestContext& ctx) {
    const std::string bad = outPath("ir9_bad.ir");
    ctx.checkTrue(writeRawFileBinary(bad, mutate(ctx, golden(ctx, "computeHalf.ir"), "@TOTAL_IR_INSTRS | 5",
                                                 "@TOTAL_IR_INSTRS | 9", "IR9")), "IR9: write bad");
    IrReader r;
    ctx.checkTrue(r.read("tests/golden/audit_module.ir"), "IR9: first read");
    ctx.checkEqual(r.getInstructions().size(), static_cast<std::size_t>(8), "IR9: 8 instructions");
    ctx.checkTrue(r.read("tests/golden/audit_module.opt1.ir"), "IR9: second read replaces the first");
    ctx.checkEqual(r.getInstructions().size(), static_cast<std::size_t>(3), "IR9: no stale instructions");
    ctx.checkEqual(r.getFormatTag(), std::string("ICC_OPT1_IR"), "IR9: tag updated");
    ctx.checkTrue(!r.read(bad), "IR9: bad read");
    ctx.checkEqual(r.getErrorCode(), kCnt, "IR9: count mismatch");
    ctx.checkTrue(r.getErrorLine() > 0, "IR9: error line reported");
    ctx.checkTrue(r.read("tests/golden/computeHalf.ir"), "IR9: recovery read");
    ctx.checkTrue(!r.hasError(), "IR9: hasError reset");
    ctx.checkEqual(r.getErrorCode(), std::string(""), "IR9: code reset");
    ctx.checkEqual(r.getErrorMessage(), std::string(""), "IR9: message reset");
    ctx.checkEqual(r.getErrorLine(), 0, "IR9: line reset");
    ctx.checkEqual(r.getFormatTag(), std::string("ICC_IR"), "IR9: tag restored");
    checkProgramsEqual(ctx, r.getInstructions(), computeHalfIr(), "IR9");
    std::remove(bad.c_str());
}

// IR10 (Stage 4B): operand typing from the 23-opcode table — every value operand
// has the instruction's DATA_TYPE (a temporary the DATA_TYPE of its definition,
// BOOL_COND for CMP_*; a sym: operand its .sym Section 4 type)
void testIR10_OperandTyping(TestContext& ctx) {
    const std::string half = golden(ctx, "computeHalf.ir");
    const std::string audit = golden(ctx, "audit_module.ir");
    expectReaderError(ctx, mutate(ctx, half, "2 | ASSIGN | uint32 | sym:1:res | %t0", "2 | ASSIGN | int32 | sym:1:res | %t0",
                                  "IR10"), kInv, "IR10_uint32_temp_used_as_int32");
    expectReaderError(ctx, mutate(ctx, audit, "3 | SUB | int32 | %t1 | lit:100 | sym:0:currentMarks",
                                  "3 | SUB | int32 | %t1 | %t0 | sym:0:currentMarks", "IR10"), kInv,
                      "IR10_bool_cond_temp_in_arithmetic");
    expectReaderError(ctx, mutate(ctx, audit, "2 | JMP_FALSE | BOOL_COND |", "2 | JMP_FALSE | int32 |", "IR10"), kInv,
                      "IR10_bool_cond_temp_as_integer_condition");

    // A sym: operand of the wrong type is only detectable with the module's .sym
    const std::string wrongSym = mutate(ctx, audit, "1 | CMP_NE | int32 |", "1 | CMP_NE | uint32 |", "IR10");
    const std::string path = outPath("ir10_sym.ir");
    ctx.checkTrue(writeRawFileBinary(path, wrongSym), "IR10: write fixture");
    IrReader r;
    ctx.checkTrue(r.read(path), "IR10: without .sym the sym: type is not checked (" + r.getErrorMessage() + ")");
    std::remove(path.c_str());
    const ModuleContext m = buildModule(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    if (m.ok) {
        expectReaderError(ctx, wrongSym, kInv, "IR10_int32_symbol_in_uint32_compare", m.context());
        IrReader ok;
        ctx.checkTrue(ok.read("tests/golden/audit_module.ir", m.context()),
                      "IR10: golden audit_module.ir is well typed (" + ok.getErrorMessage() + ")");
    }
}

} // namespace

int main() {
    ensureScratchDir();
    return runSuite("ICC Phase 4 (Stage 4A) IrReader Test Suite", {
        {"IR1_Golden_Ir_Files_Accepted_And_Consistent_With_Phase3", testIR1_GoldenFiles},
        {"IR2_Writer_Reader_Round_Trip", testIR2_RoundTrip},
        {"IR3_Tolerated_Variations", testIR3_ToleratedVariations},
        {"IR4_Header_Footer_And_Framing_Errors", testIR4_FormatErrors},
        {"IR5_Count_Accounting_Errors", testIR5_CountErrors},
        {"IR6_Class_A_Escape_Errors", testIR6_EscapeErrors},
        {"IR7_Opcode_Table_And_Rules_1_To_5", testIR7_Invariants},
        {"IR8_Rules_4_And_6_With_Sym_And_Ast", testIR8_CrossFileContext},
        {"IR9_Instance_Reuse", testIR9_Reuse},
        {"IR10_Operand_Typing", testIR10_OperandTyping}
    });
}
