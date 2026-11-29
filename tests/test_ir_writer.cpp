// Phase 4 Stage 4A: IrWriter test suite (Specification v1.4, Sections 4.1, 5.1 & 5.5).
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

std::string outPath(const std::string& name) {
    return scratchDir() + "/" + name;
}

void expectGolden(TestContext& ctx, const std::vector<IRInstruction>& prog, const std::string& tag,
                  const std::string& source, const std::string& golden, const ir_schema::Context& c,
                  const std::string& label) {
    const std::string path = outPath(label + ".ir");
    std::remove(path.c_str());
    IrWriter w;
    ctx.checkTrue(w.write(path, tag, source, prog, c), label + ": accepted (" + w.getErrorMessage() + ")");
    std::string produced;
    std::string expected;
    ctx.checkTrue(loadFileBinary(path, produced), label + ": output written");
    ctx.checkTrue(loadFileBinary(golden, expected), label + ": " + golden + " readable");
    ctx.checkEqual(produced, expected, label + ": byte-for-byte equal to " + golden + " (Spec v1.4 Sec 5.5)");
    std::remove(path.c_str());
}

// IW1: Section 5.5 computeHalf.ir, with and without the real Phase 3 .sym/.ast context
void testIW1_GoldenComputeHalf(TestContext& ctx) {
    expectGolden(ctx, computeHalfIr(), "ICC_IR", "computeHalf.citu", "tests/golden/computeHalf.ir",
                 ir_schema::Context(), "iw1_plain");
    const ModuleContext m = buildModule(ctx, readFixture(ctx, "tests/fixtures/computeHalf.citu"), "computeHalf");
    if (m.ok) {
        expectGolden(ctx, computeHalfIr(), "ICC_IR", "computeHalf.citu", "tests/golden/computeHalf.ir",
                     m.context(), "iw1_with_sym");
    }
}

// IW2: Section 5.5 audit_module.ir (ICC_IR) and audit_module.opt1.ir (ICC_OPT1_IR)
void testIW2_GoldenAuditModule(TestContext& ctx) {
    const ModuleContext m = buildModule(ctx, readFixture(ctx, "tests/fixtures/audit_module.citu"), "audit_module");
    ctx.checkEqual(m.totalAstNodes, 21, "IW2: audit_module.ast has 21 nodes (Sec 5.5)");
    const ir_schema::Context c = m.ok ? m.context() : ir_schema::Context();
    expectGolden(ctx, auditIr(), "ICC_IR", "audit_module.citu", "tests/golden/audit_module.ir", c, "iw2_ir");
    expectGolden(ctx, auditOpt1Ir(), "ICC_OPT1_IR", "audit_module.citu", "tests/golden/audit_module.opt1.ir", c,
                 "iw2_opt1");
}

// IW3: escaping, @NONE sentinels, negative literals, LF-only output, round trip
void testIW3_EscapingAndSentinels(TestContext& ctx) {
    std::vector<IRInstruction> p = richIr();
    p[1].comment = "a|b%c\nd\re";
    p[2].comment = "";
    p[21].arg1 = "lit:-2147483648";
    const std::string path = outPath("iw3.ir");
    IrWriter w;
    ctx.checkTrue(w.write(path, "ICC_IR", "multi|unit%1.citu", p), "IW3: accepted (" + w.getErrorMessage() + ")");
    std::string out;
    ctx.checkTrue(loadFileBinary(path, out), "IW3: written");
    ctx.checkTrue(out.find('\r') == std::string::npos, "IW3: LF-only (CR inside COMMENT is escaped)");
    ctx.checkTrue(out.find("@SOURCE | multi%7Cunit%251.citu\n") != std::string::npos, "IW3: @SOURCE escaped");
    ctx.checkTrue(out.find("1 | ADD | int32 | %t0 | sym:0:a | sym:1:b | -1 | a%7Cb%25c%0Ad%0De\n") != std::string::npos,
                  "IW3: COMMENT escaped in a single pass");
    ctx.checkTrue(out.find("2 | RET | int32 | @NONE | %t0 | @NONE | -1 | @NONE\n") != std::string::npos,
                  "IW3: empty COMMENT written as @NONE");
    ctx.checkTrue(out.find("21 | ASSIGN | int32 | sym:4:r | lit:-2147483648 | @NONE | -1 | r medalo ...\n") !=
                      std::string::npos, "IW3: negative literal operand");
    ctx.checkTrue(out.find("@TOTAL_IR_INSTRS | 27\n# IR_ID | OPCODE | DATA_TYPE | DEST | ARG1 | ARG2 | AST_NODE_ID | COMMENT\n") !=
                      std::string::npos, "IW3: header count and column comment");
    ctx.checkTrue(out.size() >= 10 && out.compare(out.size() - 10, 10, "@END_FILE\n") == 0, "IW3: ends with @END_FILE");
    IrReader r;
    ctx.checkTrue(r.read(path), "IW3: reads back (" + r.getErrorMessage() + ")");
    ctx.checkEqual(r.getSourceFilename(), std::string("multi|unit%1.citu"), "IW3: source round trip");
    checkProgramsEqual(ctx, r.getInstructions(), p, "IW3");
    std::remove(path.c_str());
}

void expectReject(TestContext& ctx, const std::vector<IRInstruction>& p, const std::string& label,
                  const std::string& tag = "ICC_IR", const ir_schema::Context& c = ir_schema::Context(),
                  const std::string& source = "rich.citu") {
    const std::string path = outPath("iw_reject.ir");
    std::remove(path.c_str());
    IrWriter w;
    ctx.checkTrue(!w.write(path, tag, source, p, c), label + ": IrWriter must reject");
    ctx.checkTrue(w.hasError(), label + ": hasError true");
    ctx.checkEqual(w.getErrorCode(), std::string("FATAL_IO_INVARIANT_VIOLATION"), label + ": errorCode (" + w.getErrorMessage() + ")");
    ctx.checkTrue(!fileExists(path), label + ": no output file created");
}

// IW4: opcode table, operand grammar and Rules 1-5 (no .sym needed)
void testIW4_IntraFileRejections(TestContext& ctx) {
    // Positive control
    {
        IrWriter w;
        ctx.checkTrue(w.write(outPath("iw4_ok.ir"), "ICC_IR", "rich.citu", richIr()), "IW4: rich program accepted (" +
                      w.getErrorMessage() + ")");
        std::remove(outPath("iw4_ok.ir").c_str());
    }
    std::vector<IRInstruction> p;

    expectReject(ctx, richIr(), "IW4_bad_tag", "ICC_AST");
    expectReject(ctx, {}, "IW4_empty_program");
    expectReject(ctx, computeHalfIr(), "IW4_source_none", "ICC_IR", ir_schema::Context(), "@NONE");
    p = richIr(); p[3].comment = "@NONE";                       expectReject(ctx, p, "IW4_comment_literal_none");
    p = richIr(); p[5].irId = 6;                                 expectReject(ctx, p, "IW4_id_gap");
    p = richIr(); p[5].astNodeId = -2;                           expectReject(ctx, p, "IW4_ast_node_below_minus_one");
    p = richIr(); p[1].opcode = "MOD";                           expectReject(ctx, p, "IW4_unknown_opcode");
    p = richIr(); p[1].arg1 = "sym:0:a,b";                       expectReject(ctx, p, "IW4_class_b_comma");
    // DATA_TYPE domains of the opcode table
    p = richIr(); p[1].dataType = "char";                        expectReject(ctx, p, "IW4_add_on_char");
    p = richIr(); p[13].dataType = "BOOL_COND";                  expectReject(ctx, p, "IW4_cmp_bool_cond");
    p = richIr(); p[17].dataType = "int32";                      expectReject(ctx, p, "IW4_label_with_type");
    p = richIr(); p[0].dataType = "BOOL_COND";                   expectReject(ctx, p, "IW4_func_begin_type");
    p = richIr(); p[16].dataType = "int32";                      expectReject(ctx, p, "IW4_call_void_type");
    p = richIr(); p[14].dataType = "char";                       expectReject(ctx, p, "IW4_jmp_false_char");
    // Operand kinds per slot
    p = richIr(); p[1].dest = "sym:0:a";                         expectReject(ctx, p, "IW4_add_dest_sym");
    p = richIr(); p[21].dest = "lit:3";                          expectReject(ctx, p, "IW4_assign_dest_lit");
    p = richIr(); p[22].dest = "fn:main";                        expectReject(ctx, p, "IW4_jmp_dest_fn");
    p = richIr(); p[12].arg2 = "sym:3:bx";                       expectReject(ctx, p, "IW4_field_load_arg2");
    p = richIr(); p[8].arg2 = "lit:0";                           expectReject(ctx, p, "IW4_param_arg2");
    p = richIr(); p[10].arg1 = "sym:0:a";                        expectReject(ctx, p, "IW4_call_arg1");
    p = richIr(); p[25].arg1 = "@NONE";                          expectReject(ctx, p, "IW4_ret_without_value");
    p = richIr(); p[5].arg1 = "lit:0";                           expectReject(ctx, p, "IW4_ret_void_with_value");
    p = richIr(); p[1].arg2 = "fn:add";                          expectReject(ctx, p, "IW4_fn_as_value");
    // Operand grammar
    p = richIr(); p[1].dest = "%t00";                            expectReject(ctx, p, "IW4_temp_leading_zero");
    p = richIr(); p[1].arg1 = "sym:x:a";                         expectReject(ctx, p, "IW4_sym_bad_id");
    p = richIr(); p[1].arg1 = "sym:0:9a";                        expectReject(ctx, p, "IW4_sym_bad_name");
    p = richIr(); p[1].arg2 = "lit:";                            expectReject(ctx, p, "IW4_lit_empty");
    p = richIr(); p[1].arg2 = "lit:1.5";                         expectReject(ctx, p, "IW4_lit_fraction");
    p = richIr(); p[1].arg2 = "lit:9223372036854775808";         expectReject(ctx, p, "IW4_lit_out_of_int64");
    p = richIr(); p[12].arg2 = "field:0:Box:0";                  expectReject(ctx, p, "IW4_field_too_short");
    p = richIr(); p[17].dest = "lbl:L-1";                        expectReject(ctx, p, "IW4_label_bad_name");
    p = richIr(); p[10].arg2 = "argc:-1";                        expectReject(ctx, p, "IW4_argc_negative");
    // Rule 1: blocks
    p = richIr(); p.erase(p.begin() + 3); for (std::size_t i = 0; i < p.size(); ++i) p[i].irId = static_cast<int>(i);
    expectReject(ctx, p, "IW4_missing_func_end_nested_begin");
    p = richIr(); p.pop_back();                                  expectReject(ctx, p, "IW4_missing_final_func_end");
    p = richIr(); p[3].dest = "fn:other";                        expectReject(ctx, p, "IW4_func_end_name_mismatch");
    p = richIr(); p[6].dataType = "int32";                       expectReject(ctx, p, "IW4_func_end_type_mismatch");
    p = richIr(); p[4].dest = "fn:add"; p[6].dest = "fn:add";    expectReject(ctx, p, "IW4_duplicate_function");
    p = computeHalfIr(); p.insert(p.begin(), ins(0, "LABEL", "@NONE", "lbl:X", "@NONE", "@NONE", -1, "x"));
    for (std::size_t i = 0; i < p.size(); ++i) p[i].irId = static_cast<int>(i);
    expectReject(ctx, p, "IW4_instruction_outside_function");
    // Rule 2: temporaries
    p = richIr(); p[13].arg1 = "%t5";                            expectReject(ctx, p, "IW4_temp_used_before_def");
    p = richIr(); p[12].dest = "%t0";                            expectReject(ctx, p, "IW4_temp_redefined");
    p = richIr(); p[1].dest = "%t1"; p[2].arg1 = "%t1";          expectReject(ctx, p, "IW4_temp_gap_in_ir");
    p = richIr(); p[13].arg1 = "%t2";                            expectReject(ctx, p, "IW4_temp_uses_own_dest");
    // Rule 3: labels
    p = richIr(); p[18].dest = "lbl:L_ENDIF_1"; p[22].dest = "lbl:L_ENDIF_1";
    expectReject(ctx, p, "IW4_duplicate_label");
    p = richIr(); p[22].dest = "lbl:NOWHERE";                    expectReject(ctx, p, "IW4_jump_to_undefined_label");
    p = richIr(); p.insert(p.begin() + 2, ins(0, "JMP", "@NONE", "lbl:L_WHILE_2", "@NONE", "@NONE", -1, "x"));
    for (std::size_t i = 0; i < p.size(); ++i) p[i].irId = static_cast<int>(i);
    expectReject(ctx, p, "IW4_jump_into_other_function");
    // Rule 4: PARAM grouping
    p = richIr(); p[10].arg2 = "argc:3";                         expectReject(ctx, p, "IW4_too_few_params");
    p = richIr(); p[10].arg2 = "argc:1";                         expectReject(ctx, p, "IW4_extra_param");
    p = richIr(); p[8].arg2 = "argc:1"; p[9].arg2 = "argc:0";    expectReject(ctx, p, "IW4_param_order");
    p = richIr(); p[16].arg2 = "argc:0";                         expectReject(ctx, p, "IW4_orphan_param");
    // Rule 5: returns
    p = richIr(); p[5] = ins(5, "RET", "khali", "@NONE", "lit:0", "@NONE", -1, "x"); expectReject(ctx, p, "IW4_ret_in_khali");
    p = richIr(); p[2] = ins(2, "RET_VOID", "khali", "@NONE", "@NONE", "@NONE", -1, "x");
    expectReject(ctx, p, "IW4_ret_void_in_int32");
    p = richIr(); p[2].dataType = "int16";                       expectReject(ctx, p, "IW4_ret_type_mismatch");
    p = computeHalfIr(); p[3] = ins(3, "LABEL", "@NONE", "lbl:END", "@NONE", "@NONE", -1, "x");
    expectReject(ctx, p, "IW4_last_before_func_end_not_return");

    // ICC_OPT1_IR: deleted temporaries leave gaps, but redefinition is still forbidden
    p = computeHalfIr(); p[1].dest = "%t7"; p[2].arg1 = "%t7";
    {
        IrWriter w;
        ctx.checkTrue(w.write(outPath("iw4_gap.ir"), "ICC_OPT1_IR", "computeHalf.citu", p),
                      "IW4: ICC_OPT1_IR accepts a temporary-number gap (" + w.getErrorMessage() + ")");
        std::remove(outPath("iw4_gap.ir").c_str());
    }
    expectReject(ctx, p, "IW4_gap_rejected_for_icc_ir", "ICC_IR");
}

// IW5: Rules 4 and 6 against the real .sym and .ast of the module (from Phase 2-3 output)
void testIW5_CrossFileRejections(TestContext& ctx) {
    const ModuleContext m = buildModule(ctx, richSource(), "rich");
    if (!m.ok) {
        return;
    }
    const ir_schema::Context c = m.context();
    {
        IrWriter w;
        ctx.checkTrue(w.write(outPath("iw5_ok.ir"), "ICC_IR", "rich.citu", richIr(), c),
                      "IW5: rich program agrees with rich.sym (" + w.getErrorMessage() + ")");
        std::remove(outPath("iw5_ok.ir").c_str());
    }
    std::vector<IRInstruction> p;
    p = richIr(); p[1].arg1 = "sym:9:a";                         expectReject(ctx, p, "IW5_sym_id_out_of_range", "ICC_IR", c);
    p = richIr(); p[1].arg1 = "sym:1:a";                         expectReject(ctx, p, "IW5_sym_name_mismatch", "ICC_IR", c);
    p = richIr(); p[19].arg1 = "sym:0:a";                        expectReject(ctx, p, "IW5_sym_of_other_function", "ICC_IR", c);
    p = richIr(); p[12].arg2 = "field:1:Box:0:w";                expectReject(ctx, p, "IW5_field_struct_id", "ICC_IR", c);
    p = richIr(); p[12].arg2 = "field:0:Box:1:w";                expectReject(ctx, p, "IW5_field_name_mismatch", "ICC_IR", c);
    p = richIr(); p[12].arg2 = "field:0:Box:2:z";                expectReject(ctx, p, "IW5_field_index_range", "ICC_IR", c);
    p = richIr(); p[12].dataType = "char";                       expectReject(ctx, p, "IW5_field_load_type", "ICC_IR", c);
    p = richIr(); p[11].dest = "sym:4:r";                        expectReject(ctx, p, "IW5_field_on_non_struct", "ICC_IR", c);
    p = richIr(); p[10].arg1 = "fn:nope";                        expectReject(ctx, p, "IW5_unknown_callee", "ICC_IR", c);
    p = richIr(); p[16] = ins(16, "CALL", "int32", "%t3", "fn:noop", "argc:1", -1, "x");
    // Renumber the later temporaries (%t3 -> %t4, %t4 -> %t5) so only the callee check can fail
    for (std::size_t i = 20; i < p.size(); ++i) {
        for (std::string* f : {&p[i].dest, &p[i].arg1}) {
            if (*f == "%t4") {
                *f = "%t5";
            } else if (*f == "%t3") {
                *f = "%t4";
            }
        }
    }
    {
        IrWriter w;
        ctx.checkTrue(w.write(outPath("iw5_khali_noctx.ir"), "ICC_IR", "rich.citu", p),
                      "IW5: khali-callee fixture is valid without .sym (" + w.getErrorMessage() + ")");
        std::remove(outPath("iw5_khali_noctx.ir").c_str());
    }
    expectReject(ctx, p, "IW5_call_on_khali_callee", "ICC_IR", c);
    p = richIr(); p[10].dataType = "int16";                      expectReject(ctx, p, "IW5_call_type_vs_return", "ICC_IR", c);
    p = richIr(); p[15].dataType = "int32";                      expectReject(ctx, p, "IW5_param_type_vs_signature", "ICC_IR", c);
    p = richIr(); p[9].astNodeId = m.totalAstNodes;              expectReject(ctx, p, "IW5_ast_node_out_of_range", "ICC_IR", c);
    // The same IR without the context passes: these checks need the .sym/.ast
    p = richIr(); p[1].arg1 = "sym:9:a";
    IrWriter w;
    ctx.checkTrue(w.write(outPath("iw5_noctx.ir"), "ICC_IR", "rich.citu", p), "IW5: without context only intra-file rules apply");
    std::remove(outPath("iw5_noctx.ir").c_str());
}

// IW6: OS failure leaves an empty error code; the instance then recovers; files are truncated
void testIW6_IoFailureReuseAndTruncation(TestContext& ctx) {
    IrWriter w;
    ctx.checkTrue(!w.write(scratchDir() + "/no_such_dir/x.ir", "ICC_IR", "computeHalf.citu", computeHalfIr()),
                  "IW6: write into a missing directory fails");
    ctx.checkEqual(w.getErrorCode(), std::string(""), "IW6: OS errors carry no FATAL_IO code");
    ctx.checkTrue(w.getErrorMessage().find("OS I/O error") != std::string::npos, "IW6: OS error message");
    ctx.checkTrue(!w.write(outPath("iw6.ir"), "ICC_IR", "x.citu", {}), "IW6: invalid program rejected");
    ctx.checkEqual(w.getErrorCode(), std::string("FATAL_IO_INVARIANT_VIOLATION"), "IW6: invariant code");

    const std::string path = outPath("iw6.ir");
    ctx.checkTrue(w.write(path, "ICC_IR", "rich.citu", richIr()), "IW6: large file");
    ctx.checkTrue(w.write(path, "ICC_IR", "computeHalf.citu", computeHalfIr()), "IW6: recovery write over it");
    ctx.checkTrue(!w.hasError(), "IW6: hasError reset");
    ctx.checkEqual(w.getErrorCode(), std::string(""), "IW6: errorCode reset");
    ctx.checkEqual(w.getErrorMessage(), std::string(""), "IW6: errorMessage reset");
    std::string a;
    std::string b;
    ctx.checkTrue(loadFileBinary(path, a) && loadFileBinary("tests/golden/computeHalf.ir", b), "IW6: readable");
    ctx.checkEqual(a, b, "IW6: overwritten file equals the golden exactly (no stale tail)");
    std::remove(path.c_str());
}

} // namespace

int main() {
    ensureScratchDir();
    return runSuite("ICC Phase 4 (Stage 4A) IrWriter Test Suite", {
        {"IW1_Golden_ComputeHalf_Ir", testIW1_GoldenComputeHalf},
        {"IW2_Golden_Audit_Module_Ir_And_Opt1_Ir", testIW2_GoldenAuditModule},
        {"IW3_Escaping_Sentinels_And_Round_Trip", testIW3_EscapingAndSentinels},
        {"IW4_Opcode_Table_Operands_And_Rules_1_To_5", testIW4_IntraFileRejections},
        {"IW5_Rules_4_And_6_Against_Sym_And_Ast", testIW5_CrossFileRejections},
        {"IW6_IO_Failure_Reuse_And_Truncation", testIW6_IoFailureReuseAndTruncation}
    });
}
