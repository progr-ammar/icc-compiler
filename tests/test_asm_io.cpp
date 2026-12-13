// Phase 4 Stage 4C: AsmWriter / AsmReader test suite
// (Specification v1.4, Sections 4.1, 5.1, 5.6-B/C/F and 5.7-C).
// Run from the repository root (reads tests/golden/, writes build/test_asm_io/).
//
// Golden files are the four complete assembly listings of the specification:
// computeHalf.cg1.asm, computeHalf.cg2.asm, computeHalf.opt2.asm (Section 5.6-F) and
// min_return.linked.asm (Section 5.7-C). In computeHalf.cg1.asm the three COMMENT
// fields containing '%t0' are stored as '%25t0', as Section 5.1 requires for every
// Class A field (the specification listing shows the decoded text).

#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define ICC_ASM_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ICC_ASM_MKDIR(path) mkdir(path, 0755)
#endif

#include "asm.h"
#include "asm_reader.h"
#include "asm_schema.h"
#include "asm_test_support.h"
#include "asm_writer.h"
#include "sym_test_support.h"

using namespace symtest;
using namespace asmtest;

namespace {

const std::string kDir = "build/test_asm_io";
const std::string kFmt = "FATAL_IO_FORMAT_MISMATCH";
const std::string kCnt = "FATAL_IO_COUNT_MISMATCH";
const std::string kInv = "FATAL_IO_INVARIANT_VIOLATION";
const std::string kEsc = "FATAL_IO_MALFORMED_ESCAPE";
const std::string kEnd = "FATAL_IO_MISSING_END_FILE";

std::string outPath(const std::string& name) {
    return kDir + "/" + name;
}

std::string golden(TestContext& ctx, const std::string& name) {
    std::string s;
    ctx.checkTrue(loadFileBinary("tests/golden/" + name, s), "tests/golden/" + name + " readable (run from repo root)");
    return stripCR(s);
}

void expectReaderError(TestContext& ctx, const std::string& text, const std::string& code, const std::string& label,
                       const asm_schema::Context& c = asm_schema::Context()) {
    const std::string path = outPath("bad.asm");
    ctx.checkTrue(writeRawFileBinary(path, text), label + ": write fixture");
    AsmReader r;
    ctx.checkTrue(!r.read(path, c), label + ": AsmReader must reject");
    ctx.checkTrue(r.hasError(), label + ": hasError true");
    ctx.checkEqual(r.getErrorCode(), code, label + ": errorCode (" + r.getErrorMessage() + ")");
    ctx.checkTrue(!r.getErrorMessage().empty(), label + ": non-empty message");
    ctx.checkTrue(r.getModule().records.empty() && r.getModule().format.empty() && r.getModule().memSyms.empty(),
                  label + ": failed read clears all state");
    std::remove(path.c_str());
}

bool readText(TestContext& ctx, const std::string& text, AsmReader& r, const std::string& label,
              const asm_schema::Context& c = asm_schema::Context()) {
    const std::string path = outPath("ok.asm");
    ctx.checkTrue(writeRawFileBinary(path, text), label + ": write fixture");
    const bool ok = r.read(path, c);
    ctx.checkTrue(ok, label + ": AsmReader accepts (" + r.getErrorMessage() + ")");
    std::remove(path.c_str());
    return ok;
}

struct GoldenFile {
    const char* name;
    const char* tag;
    std::size_t records;
    std::size_t syms;
    std::size_t temps;
};

const std::vector<GoldenFile>& goldenFiles() {
    static const std::vector<GoldenFile> kFiles = {
        {"computeHalf.cg1.asm", "ICC_CG1_ASM", 17, 2, 1},
        {"computeHalf.cg2.asm", "ICC_CG2_ASM", 15, 2, 0},
        {"computeHalf.opt2.asm", "ICC_OPT2_ASM", 12, 2, 0},
        {"min_return.linked.asm", "ICC_LINKED_ASM", 15, 0, 0}
    };
    return kFiles;
}

// AIO1: the four specification listings are accepted and decoded field for field
void testAIO1_GoldenFilesAccepted(TestContext& ctx) {
    for (const GoldenFile& g : goldenFiles()) {
        AsmReader r;
        ctx.checkTrue(r.read(std::string("tests/golden/") + g.name), std::string(g.name) + " accepted (" +
                                                                    r.getErrorMessage() + ")");
        const AsmModule& m = r.getModule();
        ctx.checkEqual(m.format, std::string(g.tag), std::string(g.name) + ": tag");
        ctx.checkEqual(m.records.size(), g.records, std::string(g.name) + ": @TOTAL_RECORDS");
        ctx.checkEqual(m.memSyms.size(), g.syms, std::string(g.name) + ": @MEM_SYM lines");
        ctx.checkEqual(m.memTemps.size(), g.temps, std::string(g.name) + ": @MEM_TEMP lines");
        ctx.checkEqual(m.memFuncs.size(), static_cast<std::size_t>(1), std::string(g.name) + ": one @MEM_FUNC");
    }
    AsmReader r;
    if (r.read("tests/golden/computeHalf.cg1.asm")) {
        const AsmModule& m = r.getModule();
        ctx.checkEqual(m.source, std::string("computeHalf.citu"), "cg1: @SOURCE");
        ctx.checkEqual(m.memFuncs[0].stackFrameBytes, 8, "cg1: frame 8");
        ctx.checkEqual(m.memSyms[0].ebpOffset, 8, "cg1: base at +8");
        ctx.checkEqual(m.memSyms[1].ebpOffset, -4, "cg1: res at -4");
        ctx.checkEqual(m.memTemps[0].tempName, std::string("%t0"), "cg1: TEMP_NAME is raw Class D %t0");
        ctx.checkEqual(m.memTemps[0].ebpOffset, -8, "cg1: %t0 at -8");
        const AsmRecord& sub = m.records[5];
        ctx.checkEqual(sub.nasmText, std::string("sub esp, 8"), "cg1 rec5 text");
        ctx.checkEqual(sub.comment, std::string("allocate res and %t0"), "cg1 rec5: '%25t0' decodes to '%t0'");
        const AsmRecord& lbl = m.records[2];
        ctx.checkTrue(lbl.recKind == "LBL" && lbl.field1 == "computeHalf" && lbl.field2 == "FUNC_ENTRY" &&
                      lbl.field3 == "computeHalf" && lbl.astNodeId == 1, "cg1 rec2: FUNC_ENTRY label fields");
        const AsmRecord& div = m.records[9];
        ctx.checkTrue(div.recKind == "INS" && div.field1 == "div" && div.field2 == "ecx" && div.field3 == "@NONE" &&
                      div.dataType == "uint32" && div.astNodeId == 9, "cg1 rec9: div fields");
        const AsmRecord& dir = m.records[1];
        ctx.checkTrue(dir.recKind == "DIR" && dir.field1 == "GLOBAL" && dir.field2 == "computeHalf" &&
                      dir.field3 == "@NONE" && dir.dataType == "@NONE" && dir.astNodeId == -1,
                      "cg1 rec1: GLOBAL directive fields");
    }
    // The AST_NODE_IDs of computeHalf (14 nodes) are all in range; min_return has 7
    // nodes but its linked file mixes modules, so the range check is skipped there
    asm_schema::Context c;
    c.totalAstNodes = 14;
    ctx.checkTrue(r.read("tests/golden/computeHalf.cg1.asm", c), "cg1 accepted with @TOTAL_NODES 14");
    c.totalAstNodes = 3;
    ctx.checkTrue(r.read("tests/golden/min_return.linked.asm", c), "linked file ignores the per-module node range");
}

// AIO2: AsmWriter reproduces every specification listing byte-for-byte
void testAIO2_WriterRoundTrip(TestContext& ctx) {
    for (const GoldenFile& g : goldenFiles()) {
        AsmReader r;
        if (!r.read(std::string("tests/golden/") + g.name)) {
            ctx.fail(std::string(g.name) + ": read failed: " + r.getErrorMessage());
            continue;
        }
        AsmWriter w;
        const std::string out = outPath(std::string("rt_") + g.name);
        ctx.checkTrue(w.write(out, r.getModule()), std::string(g.name) + ": write (" + w.getErrorMessage() + ")");
        std::string produced;
        ctx.checkTrue(loadFileBinary(out, produced), std::string(g.name) + ": produced readable");
        ctx.checkTrue(produced == golden(ctx, g.name), std::string(g.name) + ": AsmWriter output is byte-identical");
        AsmReader again;
        ctx.checkTrue(again.read(out), std::string(g.name) + ": re-read");
        checkModulesEqual(ctx, again.getModule(), r.getModule(), g.name);
        std::remove(out.c_str());
    }
}

// AIO3: tolerated variations (Section 5.1 rules 1, 5; Section 5.6-C rule 6)
void testAIO3_ToleratedVariations(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.cg1.asm");
    std::string crlf;
    for (char c : g) {
        if (c == '\n') {
            crlf.push_back('\r');
        }
        crlf.push_back(c);
    }
    AsmReader r;
    readText(ctx, crlf, r, "AIO3_crlf");
    readText(ctx, mutate(ctx, g, "section .text", "; # a comment line\n\nsection .text", "AIO3"), r,
             "AIO3_comment_and_empty_lines");
    readText(ctx, mutate(ctx, g, "div ecx                        ;", "div ecx ;", "AIO3"), r, "AIO3_minimal_padding");
    readText(ctx, mutate(ctx, g, "div ecx                        ;", "div ecx\t\t\t;", "AIO3"), r, "AIO3_tab_padding");
    readText(ctx, mutate(ctx, g, "; @END_FILE\n", "; @END_FILE\n; # trailer\n\n", "AIO3"), r, "AIO3_comment_after_end");
    readText(ctx, mutate(ctx, g, "| export symbol", "| @NONE", "AIO3"), r, "AIO3_none_comment");
    if (r.read("tests/golden/computeHalf.cg1.asm")) {
        ctx.checkEqual(r.getModule().records[1].comment, std::string("export symbol"), "AIO3: reader state replaced");
    }
}

// AIO4: header, footer, framing and field-syntax errors
void testAIO4_FormatErrors(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.cg1.asm");
    expectReaderError(ctx, "\xEF\xBB\xBF" + g, kFmt, "AIO4_bom");
    expectReaderError(ctx, mutate(ctx, g, "ICC_CG1_ASM", "ICC_CG9_ASM", "AIO4"), kFmt, "AIO4_bad_tag");
    expectReaderError(ctx, mutate(ctx, g, "| v1.0", "| v2.0", "AIO4"), kFmt, "AIO4_bad_version");
    expectReaderError(ctx, mutate(ctx, g, "; @SOURCE | computeHalf.citu\n", "", "AIO4"), kFmt, "AIO4_missing_source");
    expectReaderError(ctx, mutate(ctx, g, "; @TOTAL_RECORDS | 17", "; @TOTAL_RECORDS | many", "AIO4"), kFmt,
                      "AIO4_bad_total");
    expectReaderError(ctx, mutate(ctx, g, "; @END_FILE\n", "", "AIO4"), kEnd, "AIO4_missing_end_file");
    expectReaderError(ctx, g + "ret\n", kFmt, "AIO4_data_after_end_file");
    expectReaderError(ctx, mutate(ctx, g, "| 9 | unsigned divide", "| unsigned divide", "AIO4"), kFmt,
                      "AIO4_ins_field_count");
    expectReaderError(ctx, mutate(ctx, g, "; @DIR | 1 | GLOBAL | computeHalf | export symbol",
                                  "; @DIR | 1 | GLOBAL | computeHalf | -1 | export symbol", "AIO4"), kFmt,
                      "AIO4_dir_field_count");
    expectReaderError(ctx, mutate(ctx, g, "; @INS | 3 |", "; @OPC | 3 |", "AIO4"), kFmt, "AIO4_unknown_record_kind");
    expectReaderError(ctx, mutate(ctx, g, "ret                            ; @INS", "ret", "AIO4"), kFmt,
                      "AIO4_line_without_metadata");
    expectReaderError(ctx, mutate(ctx, g, "; @END_FILE", "; @MEM_FUNC | other | 0\n; @END_FILE", "AIO4"), kFmt,
                      "AIO4_memory_map_after_records");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_SYM | 0 | base | computeHalf | 4 | +8",
                                  "; @MEM_SYM | 0 | base | computeHalf | 4 | 8", "AIO4"), kFmt,
                      "AIO4_unsigned_ebp_offset");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC | computeHalf | 8", "; @MEM_FUNC | computeHalf", "AIO4"), kFmt,
                      "AIO4_mem_func_shape");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC | computeHalf | 8", "; @MEM_STACK | computeHalf | 8", "AIO4"),
                      kFmt, "AIO4_unknown_metadata");
    expectReaderError(ctx, mutate(ctx, g, "| div | ecx | @NONE |", "| div | ecx,edx | @NONE |", "AIO4"), kFmt,
                      "AIO4_class_d_comma");
    expectReaderError(ctx, mutate(ctx, g, "| div | ecx | @NONE | uint32 |", "| div | ecx | @NONE | u$32 |", "AIO4"),
                      kFmt, "AIO4_class_b_data_type");
    expectReaderError(ctx, mutate(ctx, g, "| uint32 | 9 | zero", "| uint32 | nine | zero", "AIO4"), kFmt,
                      "AIO4_bad_ast_node_id");
    expectReaderError(ctx, mutate(ctx, g, "| unsigned divide edx:eax by ecx", "| ", "AIO4"), kFmt, "AIO4_empty_comment");
}

// AIO5: @TOTAL_RECORDS accounting
void testAIO5_CountErrors(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.cg1.asm");
    expectReaderError(ctx, mutate(ctx, g, "; @TOTAL_RECORDS | 17", "; @TOTAL_RECORDS | 16", "AIO5"), kCnt,
                      "AIO5_more_records_than_declared");
    expectReaderError(ctx, mutate(ctx, g, "; @TOTAL_RECORDS | 17", "; @TOTAL_RECORDS | 18", "AIO5"), kCnt,
                      "AIO5_fewer_records_than_declared");
}

// AIO6: Class A escaping of @SOURCE and COMMENT (Section 5.1)
void testAIO6_EscapeErrors(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.cg1.asm");
    // The specification listing prints the decoded comment; a raw '%' is malformed
    expectReaderError(ctx, mutate(ctx, g, "allocate res and %25t0", "allocate res and %t0", "AIO6"), kEsc,
                      "AIO6_raw_percent_in_comment");
    expectReaderError(ctx, mutate(ctx, g, "| code section", "| code %7c section", "AIO6"), kEsc,
                      "AIO6_lowercase_hex");
    expectReaderError(ctx, mutate(ctx, g, "; @SOURCE | computeHalf.citu", "; @SOURCE | compute%Half.citu", "AIO6"),
                      kEsc, "AIO6_bad_escape_in_source");
    AsmReader r;
    if (readText(ctx, mutate(ctx, g, "| code section", "| a%7Cb%25c%0Ad;e", "AIO6"), r, "AIO6_escaped_comment")) {
        ctx.checkEqual(r.getModule().records[0].comment, std::string("a|b%c\nd;e"), "AIO6: comment decoded in one pass");
    }
}

// AIO7: AsmReader validation protocol, Section 5.6-C rules 1-7
void testAIO7_Invariants(TestContext& ctx) {
    const std::string g = golden(ctx, "computeHalf.cg1.asm");
    const std::string l = golden(ctx, "min_return.linked.asm");
    const std::string c2 = golden(ctx, "computeHalf.cg2.asm");
    // Rule 1: REC_IDs
    expectReaderError(ctx, mutate(ctx, g, "; @INS | 4 |", "; @INS | 5 |", "AIO7"), kInv, "AIO7_rec_id_gap");
    // Rule 3: directives
    expectReaderError(ctx, mutate(ctx, g, "section .text                  ; @DIR | 0 | SECTION | .text",
                                  "section .data                  ; @DIR | 0 | SECTION | .data", "AIO7"), kInv,
                      "AIO7_section_not_text");
    expectReaderError(ctx, mutate(ctx, g, "global computeHalf             ; @DIR | 1 | GLOBAL | computeHalf",
                                  "global other                   ; @DIR | 1 | GLOBAL | other", "AIO7"), kInv,
                      "AIO7_global_without_label");
    expectReaderError(ctx, mutate(ctx, g, "global computeHalf             ; @DIR | 1 | GLOBAL | computeHalf",
                                  "extern computeHalf             ; @DIR | 1 | EXTERN | computeHalf", "AIO7"), kInv,
                      "AIO7_extern_defined_here");
    expectReaderError(ctx, mutate(ctx, g, "global computeHalf             ; @DIR | 1 | GLOBAL | computeHalf",
                                  "global computeHalf             ; @DIR | 1 | EXPORT | computeHalf", "AIO7"), kInv,
                      "AIO7_bad_dir_kind");
    // Rule 4: AST_NODE_ID range against the module's .ast
    asm_schema::Context c;
    c.totalAstNodes = 9;   // computeHalf records refer to nodes 9 and 12
    expectReaderError(ctx, g, kInv, "AIO7_ast_node_out_of_range", c);
    expectReaderError(ctx, mutate(ctx, g, "| uint32 | 9 | zero", "| uint32 | -2 | zero", "AIO7"), kInv,
                      "AIO7_ast_node_below_minus_one");
    // Rule 5: labels and targets
    expectReaderError(ctx, mutate(ctx, l, "; @LBL | 11 | _start | FUNC_ENTRY | _start",
                                  "; @LBL | 11 | _start | ENTRY | _start", "AIO7"), kInv, "AIO7_bad_label_kind");
    expectReaderError(ctx, mutate(ctx, l, "call main                      ; @INS | 12 | call | main",
                                  "call nowhere                   ; @INS | 12 | call | nowhere", "AIO7"), kInv,
                      "AIO7_call_unknown_symbol");
    expectReaderError(ctx, mutate(ctx, l, "_start:                        ; @LBL | 11 | _start",
                                  "main:                          ; @LBL | 11 | main", "AIO7"), kInv,
                      "AIO7_duplicate_label");
    const std::string withJump = mutate(ctx, l, "xor eax, eax                   ; @INS | 7 | xor | eax | eax |",
                                        "jmp L_X                        ; @INS | 7 | jmp | L_X | @NONE |", "AIO7");
    expectReaderError(ctx, withJump, kInv, "AIO7_jump_to_missing_label");
    const std::string branchElsewhere =
        mutate(ctx, mutate(ctx, l, "xor eax, eax                   ; @INS | 7 | xor | eax | eax |",
                           "jmp L_X                        ; @INS | 7 | jmp | L_X | @NONE |", "AIO7"),
               "push eax                       ; @INS | 13 | push | eax | @NONE | int32 | -1 | pass eax as uExitCode",
               "L_X:                           ; @LBL | 13 | L_X | BRANCH_TARGET | _start | -1 | other function",
               "AIO7");
    expectReaderError(ctx, branchElsewhere, kInv, "AIO7_jump_to_label_of_other_function");
    expectReaderError(ctx, mutate(ctx, l, "; @LBL | 4 | main | FUNC_ENTRY | main", "; @LBL | 4 | main | FUNC_ENTRY | other",
                                  "AIO7"), kInv, "AIO7_func_entry_enclosing_mismatch");
    // Rule 6: NASM text consistency
    expectReaderError(ctx, mutate(ctx, g, "div ecx                        ; @INS", "idiv ecx                       ; @INS",
                                  "AIO7"), kInv, "AIO7_nasm_text_opcode_mismatch");
    expectReaderError(ctx, mutate(ctx, g, "mov ebp, esp                   ; @INS", "mov ebp,esp                    ; @INS",
                                  "AIO7"), kInv, "AIO7_nasm_text_spacing_mismatch");
    expectReaderError(ctx, mutate(ctx, g, "| ret | @NONE | @NONE |", "| ret | @NONE | eax |", "AIO7"), kInv,
                      "AIO7_op2_without_op1");
    // Rule 7: memory map
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC | computeHalf | 8", "; @MEM_FUNC | computeHalf | 6", "AIO7"), kInv,
                      "AIO7_frame_not_multiple_of_4");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC | computeHalf | 8", "; @MEM_FUNC | computeHalf | 4", "AIO7"), kInv,
                      "AIO7_temp_slot_outside_frame");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_TEMP | %t0 | computeHalf | 4 | -8",
                                  "; @MEM_TEMP | %t0 | computeHalf | 4 | -4", "AIO7"), kInv, "AIO7_overlapping_slots");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_SYM | 0 | base | computeHalf | 4 | +8",
                                  "; @MEM_SYM | 0 | base | computeHalf | 4 | +4", "AIO7"), kInv,
                      "AIO7_parameter_below_plus_8");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_SYM | 1 | res | computeHalf | 4 | -4",
                                  "; @MEM_SYM | 1 | res | computeHalf | 3 | -4", "AIO7"), kInv, "AIO7_bad_arch_size");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_SYM | 1 | res", "; @MEM_SYM | 2 | res", "AIO7"), kInv,
                      "AIO7_sym_id_gap");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_SYM | 1 | res | computeHalf", "; @MEM_SYM | 1 | res | other", "AIO7"),
                      kInv, "AIO7_slot_of_unknown_function");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC | computeHalf | 8", "; @MEM_FUNC | computeHalf | 8\n; @MEM_FUNC | ghost | 0",
                                  "AIO7"), kInv, "AIO7_mem_func_without_label");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_TEMP | %t0", "; @MEM_TEMP | %x0", "AIO7"), kInv, "AIO7_bad_temp_name");
    // Phase 5 / 7 / 8 resolutions of Section 5.6-B: a temporary that CodeGen 2 keeps in
    // memory keeps its @MEM_TEMP line in .cg2.asm, .opt2.asm and .linked.asm, fully
    // validated; Option B's .opt1.asm has none (still rejected)
    AsmReader spillReader;
    const std::string spill = "; @MEM_SYM | 1 | res | computeHalf | 4 | -4\n; @MEM_TEMP | %t0 | computeHalf | 4 | -8";
    const std::string cg2Spill = mutate(ctx, mutate(ctx, c2, "; @MEM_FUNC | computeHalf | 4", "; @MEM_FUNC | computeHalf | 8",
                                                    "AIO7"), "; @MEM_SYM | 1 | res | computeHalf | 4 | -4", spill, "AIO7");
    readText(ctx, cg2Spill, spillReader, "AIO7_mem_temp_allowed_in_cg2");
    const std::string o2 = golden(ctx, "computeHalf.opt2.asm");
    const std::string opt2Spill = mutate(ctx, mutate(ctx, o2, "; @MEM_FUNC | computeHalf | 4",
                                                     "; @MEM_FUNC | computeHalf | 8", "AIO7"),
                                         "; @MEM_SYM | 1 | res | computeHalf | 4 | -4", spill, "AIO7");
    readText(ctx, opt2Spill, spillReader, "AIO7_mem_temp_allowed_in_opt2");
    expectReaderError(ctx, mutate(ctx, opt2Spill, "; @MEM_TEMP | %t0 | computeHalf | 4 | -8",
                                  "; @MEM_TEMP | %t0 | computeHalf | 4 | -4", "AIO7"),
                      kInv, "AIO7_opt2_mem_temp_still_fully_validated");
    // Phase 8 resolution (Section 5.7-B rule 2): the Linker copies @MEM_TEMP unchanged,
    // and the lines are validated like everywhere else
    const std::string linkedSpill = mutate(ctx, mutate(ctx, l, "; @MEM_FUNC | main | 0", "; @MEM_FUNC | main | 4", "AIO7"),
                                           "; @MEM_FUNC | main | 4",
                                           "; @MEM_FUNC | main | 4\n; @MEM_TEMP | %t0 | main | 4 | -4", "AIO7");
    readText(ctx, linkedSpill, spillReader, "AIO7_mem_temp_allowed_in_linked");
    expectReaderError(ctx, mutate(ctx, linkedSpill, "; @MEM_TEMP | %t0 | main | 4 | -4",
                                  "; @MEM_TEMP | %t0 | main | 4 | -8", "AIO7"),
                      kInv, "AIO7_linked_mem_temp_outside_frame");
    expectReaderError(ctx, mutate(ctx, c2, "; @MEM_SYM | 1 | res | computeHalf | 4 | -4",
                                  "; @MEM_SYM | 1 | res | computeHalf | 4 | -4\n; @MEM_TEMP | %t0 | computeHalf | 4 | -8",
                                  "AIO7"), kInv, "AIO7_cg2_mem_temp_outside_frame");
    expectReaderError(ctx, mutate(ctx, c2, "; @MEM_SYM | 1 | res | computeHalf | 4 | -4",
                                  "; @MEM_SYM | 1 | res | computeHalf | 4 | -4\n; @MEM_TEMP | %t0 | computeHalf | 4 | -4",
                                  "AIO7"), kInv, "AIO7_cg2_mem_temp_overlaps_local");
    expectReaderError(ctx, mutate(ctx, cg2Spill, "ICC_CG2_ASM", "ICC_OPT1_ASM", "AIO7"), kInv, "AIO7_mem_temp_in_opt1_asm");
    const std::string withStruct = "; @MEM_STRUCT | Box | 8 | width:0:4,height:4:4\n";
    AsmReader ok;
    readText(ctx, mutate(ctx, g, "; @MEM_FUNC", withStruct + "; @MEM_FUNC", "AIO7"), ok, "AIO7_valid_struct_layout");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC", "; @MEM_STRUCT | Box | 12 | width:0:4,height:4:4\n; @MEM_FUNC",
                                  "AIO7"), kInv, "AIO7_struct_total_bytes");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC", "; @MEM_STRUCT | Box | 8 | width:0:4,height:2:4\n; @MEM_FUNC",
                                  "AIO7"), kInv, "AIO7_struct_slot_offset");
    expectReaderError(ctx, mutate(ctx, g, "; @MEM_FUNC", "; @MEM_STRUCT | Box | 8 | width:0:4,height\n; @MEM_FUNC",
                                  "AIO7"), kInv, "AIO7_struct_malformed_tuple");
}

AsmModule tinyModule() {
    AsmModule m;
    m.format = "ICC_CG2_ASM";
    m.source = "tiny|%.citu";
    m.memFuncs.push_back(MemFuncInfo{"main", 0});
    auto rec = [&](const char* kind, const char* f1, const char* f2, const char* f3, const char* dt, int node,
                   const char* comment) {
        AsmRecord r;
        r.recId = static_cast<int>(m.records.size());
        r.recKind = kind;
        r.field1 = f1;
        r.field2 = f2;
        r.field3 = f3;
        r.dataType = dt;
        r.astNodeId = node;
        r.comment = comment;
        r.nasmText = asm_schema::canonicalText(r);
        m.records.push_back(r);
    };
    rec("DIR", "SECTION", ".text", "@NONE", "@NONE", -1, "code section");
    rec("DIR", "GLOBAL", "main", "@NONE", "@NONE", -1, "");
    rec("LBL", "main", "FUNC_ENTRY", "main", "@NONE", 1, "entry");
    rec("INS", "push", "ebp", "@NONE", "@NONE", 1, "save ebp");
    rec("INS", "mov", "ebp", "esp", "@NONE", 1, "set frame pointer");
    rec("INS", "mov", "eax", "0", "int32", 5, "a|b%c");
    rec("INS", "mov", "esp", "ebp", "@NONE", 5, "restore esp");
    rec("INS", "pop", "ebp", "@NONE", "@NONE", 5, "restore ebp");
    rec("INS", "ret", "@NONE", "@NONE", "int32", 5, "return");
    return m;
}

// AIO8: AsmWriter validation, escaping, @NONE sentinels and OS failures
void testAIO8_Writer(TestContext& ctx) {
    AsmWriter w;
    const std::string path = outPath("tiny.asm");
    ctx.checkTrue(w.write(path, tinyModule()), "AIO8: tiny module written (" + w.getErrorMessage() + ")");
    std::string text;
    ctx.checkTrue(loadFileBinary(path, text), "AIO8: tiny readable");
    ctx.checkTrue(text.find("; @SOURCE | tiny%7C%25.citu\n") != std::string::npos, "AIO8: @SOURCE escaped");
    ctx.checkTrue(text.find("| GLOBAL | main | @NONE\n") != std::string::npos, "AIO8: empty comment written @NONE");
    ctx.checkTrue(text.find("| 5 | a%7Cb%25c\n") != std::string::npos, "AIO8: comment escaped");
    ctx.checkTrue(text.find("mov eax, 0                     ; @INS") != std::string::npos, "AIO8: column-31 padding");
    ctx.checkTrue(text.find('\r') == std::string::npos, "AIO8: LF only");
    AsmReader r;
    ctx.checkTrue(r.read(path), "AIO8: tiny re-read (" + r.getErrorMessage() + ")");
    checkModulesEqual(ctx, r.getModule(), tinyModule(), "AIO8 round trip");

    AsmModule bad = tinyModule();
    bad.records[6].nasmText = "mov esp,ebp";
    const std::string badPath = outPath("bad_out.asm");
    std::remove(badPath.c_str());
    ctx.checkTrue(!w.write(badPath, bad), "AIO8: non-canonical text refused");
    ctx.checkEqual(w.getErrorCode(), kInv, "AIO8: INVARIANT code");
    ctx.checkTrue(!fileExists(badPath), "AIO8: no file created on validation failure");
    bad = tinyModule();
    bad.records[3].comment = "@NONE";
    ctx.checkTrue(!w.write(badPath, bad), "AIO8: literal @NONE comment refused");
    bad = tinyModule();
    bad.source = "@NONE";
    ctx.checkTrue(!w.write(badPath, bad), "AIO8: literal @NONE source refused");
    bad = tinyModule();
    bad.records[5].recId = 9;
    ctx.checkTrue(!w.write(badPath, bad), "AIO8: non-sequential REC_ID refused");
    ctx.checkTrue(!fileExists(badPath), "AIO8: still no file");
    asm_schema::Context c;
    c.totalAstNodes = 5;
    ctx.checkTrue(!w.write(badPath, tinyModule(), c), "AIO8: AST_NODE_ID 5 of a 5-node .ast refused");

    ctx.checkTrue(!w.write(kDir + "/no_such_dir/x.asm", tinyModule()), "AIO8: missing directory fails");
    ctx.checkEqual(w.getErrorCode(), std::string(""), "AIO8: OS failure has empty code");
    ctx.checkTrue(w.getErrorMessage().find("OS I/O error") != std::string::npos, "AIO8: OS message");
    ctx.checkTrue(w.write(path, tinyModule()) && !w.hasError() && w.getErrorCode().empty(), "AIO8: writer reuse");
    std::remove(path.c_str());
}

// AIO9: AsmReader instance reuse across success and failure
void testAIO9_Reuse(TestContext& ctx) {
    AsmReader r;
    ctx.checkTrue(r.read("tests/golden/computeHalf.cg1.asm"), "AIO9: first read");
    ctx.checkTrue(r.read("tests/golden/min_return.linked.asm"), "AIO9: second read");
    ctx.checkEqual(r.getModule().memTemps.size(), static_cast<std::size_t>(0), "AIO9: no stale @MEM_TEMP");
    ctx.checkEqual(r.getModule().format, std::string("ICC_LINKED_ASM"), "AIO9: tag replaced");
    ctx.checkTrue(!r.read(kDir + "/absent.asm"), "AIO9: missing file");
    ctx.checkEqual(r.getErrorCode(), std::string(""), "AIO9: OS error has empty code");
    ctx.checkTrue(r.getModule().records.empty(), "AIO9: failure clears the module");
    ctx.checkTrue(r.read("tests/golden/computeHalf.cg2.asm"), "AIO9: recovery read");
    ctx.checkTrue(!r.hasError() && r.getErrorCode().empty() && r.getErrorMessage().empty() && r.getErrorLine() == 0,
                  "AIO9: error state reset");
    ctx.checkEqual(r.getModule().records.size(), static_cast<std::size_t>(15), "AIO9: 15 records");
}

} // namespace

int main() {
    ICC_ASM_MKDIR("build");
    ICC_ASM_MKDIR(kDir.c_str());
    return runSuite("ICC Phase 4 (Stage 4C) AsmWriter / AsmReader Test Suite", {
        {"AIO1_Specification_Listings_Accepted", testAIO1_GoldenFilesAccepted},
        {"AIO2_Writer_Reproduces_Listings_Byte_For_Byte", testAIO2_WriterRoundTrip},
        {"AIO3_Tolerated_Variations", testAIO3_ToleratedVariations},
        {"AIO4_Header_Footer_Framing_And_Field_Errors", testAIO4_FormatErrors},
        {"AIO5_Count_Accounting_Errors", testAIO5_CountErrors},
        {"AIO6_Class_A_Escape_Errors", testAIO6_EscapeErrors},
        {"AIO7_Validation_Protocol_Rules_1_To_7", testAIO7_Invariants},
        {"AIO8_Writer_Validation_Escaping_And_IO", testAIO8_Writer},
        {"AIO9_Reader_Instance_Reuse", testAIO9_Reuse}
    });
}
