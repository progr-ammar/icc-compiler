#ifndef ICC_ASM_TEST_SUPPORT_H
#define ICC_ASM_TEST_SUPPORT_H

// Shared helpers for test_asm_io.cpp and test_codegen1.cpp (Stage 4C).

#include <string>
#include <vector>

#include "asm.h"
#include "sym_test_support.h"

namespace asmtest {

using symtest::TestContext;

inline std::string stripCR(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c != '\r') {
            out.push_back(c);
        }
    }
    return out;
}

inline void checkModulesEqual(TestContext& ctx, const AsmModule& a, const AsmModule& b, const std::string& label) {
    ctx.checkEqual(a.format, b.format, label + ": format");
    ctx.checkEqual(a.source, b.source, label + ": source");
    ctx.checkEqual(a.memStructs.size(), b.memStructs.size(), label + ": @MEM_STRUCT count");
    for (std::size_t i = 0; i < a.memStructs.size() && i < b.memStructs.size(); ++i) {
        ctx.checkEqual(a.memStructs[i].structName, b.memStructs[i].structName, label + ": struct name");
        ctx.checkEqual(a.memStructs[i].totalSlotBytes, b.memStructs[i].totalSlotBytes, label + ": struct bytes");
        ctx.checkEqual(a.memStructs[i].fieldLayout, b.memStructs[i].fieldLayout, label + ": struct layout");
    }
    ctx.checkEqual(a.memFuncs.size(), b.memFuncs.size(), label + ": @MEM_FUNC count");
    for (std::size_t i = 0; i < a.memFuncs.size() && i < b.memFuncs.size(); ++i) {
        ctx.checkEqual(a.memFuncs[i].funcName, b.memFuncs[i].funcName, label + ": func name");
        ctx.checkEqual(a.memFuncs[i].stackFrameBytes, b.memFuncs[i].stackFrameBytes, label + ": frame bytes");
    }
    ctx.checkEqual(a.memSyms.size(), b.memSyms.size(), label + ": @MEM_SYM count");
    for (std::size_t i = 0; i < a.memSyms.size() && i < b.memSyms.size(); ++i) {
        const MemSymInfo& x = a.memSyms[i];
        const MemSymInfo& y = b.memSyms[i];
        ctx.checkTrue(x.symId == y.symId && x.identName == y.identName && x.enclosingFunc == y.enclosingFunc &&
                      x.archByteSize == y.archByteSize && x.ebpOffset == y.ebpOffset,
                      label + ": @MEM_SYM " + std::to_string(i));
    }
    ctx.checkEqual(a.memTemps.size(), b.memTemps.size(), label + ": @MEM_TEMP count");
    for (std::size_t i = 0; i < a.memTemps.size() && i < b.memTemps.size(); ++i) {
        const MemTempInfo& x = a.memTemps[i];
        const MemTempInfo& y = b.memTemps[i];
        ctx.checkTrue(x.tempName == y.tempName && x.enclosingFunc == y.enclosingFunc &&
                      x.archByteSize == y.archByteSize && x.ebpOffset == y.ebpOffset,
                      label + ": @MEM_TEMP " + std::to_string(i));
    }
    ctx.checkEqual(a.records.size(), b.records.size(), label + ": record count");
    for (std::size_t i = 0; i < a.records.size() && i < b.records.size(); ++i) {
        const AsmRecord& x = a.records[i];
        const AsmRecord& y = b.records[i];
        const std::string p = label + " rec[" + std::to_string(i) + "]";
        ctx.checkEqual(x.recId, y.recId, p + ".recId");
        ctx.checkEqual(x.recKind, y.recKind, p + ".recKind");
        ctx.checkEqual(x.nasmText, y.nasmText, p + ".nasmText");
        ctx.checkEqual(x.field1, y.field1, p + ".field1");
        ctx.checkEqual(x.field2, y.field2, p + ".field2");
        ctx.checkEqual(x.field3, y.field3, p + ".field3");
        ctx.checkEqual(x.dataType, y.dataType, p + ".dataType");
        ctx.checkEqual(x.astNodeId, y.astNodeId, p + ".astNodeId");
        ctx.checkEqual(x.comment, y.comment, p + ".comment");
    }
}

} // namespace asmtest

#endif // ICC_ASM_TEST_SUPPORT_H
