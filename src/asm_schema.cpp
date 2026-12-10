#include "asm_schema.h"

#include <cstddef>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace asm_schema {

namespace {

bool fail(Violation& out, int index, const std::string& msg) {
    out.index = index;
    out.message = msg;
    return false;
}

bool isIdentifier(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    const char f = s[0];
    if (!((f >= 'a' && f <= 'z') || (f >= 'A' && f <= 'Z') || f == '_')) {
        return false;
    }
    for (char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

// Assembly symbol / label name: identifier characters plus '@' and '.' (e.g. _ExitProcess@4)
bool isAsmSymbol(const std::string& s) {
    if (s.empty() || s == "@NONE" || (s[0] >= '0' && s[0] <= '9')) {
        return false;
    }
    for (char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '@' ||
              c == '.')) {
            return false;
        }
    }
    return true;
}

bool isDataType(const std::string& t) {
    return t == "int16" || t == "int32" || t == "uint16" || t == "uint32" || t == "char" || t == "khali" ||
           t == "@NONE";
}

bool isTempName(const std::string& s) {
    if (s.size() < 3 || s[0] != '%' || s[1] != 't') {
        return false;
    }
    if (s.size() > 3 && s[2] == '0') {
        return false;
    }
    for (std::size_t i = 2; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
    }
    return s.size() <= 12;
}

bool parseNonNegative(const std::string& s, int& out) {
    if (s.empty() || s.size() > 9) {
        return false;
    }
    int v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

bool isJump(const std::string& op) {
    static const std::set<std::string> kJumps = {"je", "jne", "jl", "jg", "jle", "jge", "jb", "ja", "jbe", "jae", "jmp"};
    return kJumps.count(op) != 0;
}

// The 4-byte-aligned stack slot a memory-map entry occupies (Section 5.6-A4)
int slotBytes(int archByteSize) {
    return archByteSize < 4 ? 4 : archByteSize;
}

struct Slot {
    int lo;
    int hi;          // exclusive
    std::string what;
};

} // namespace

bool isValidTag(const std::string& tag) {
    return tag == "ICC_CG1_ASM" || tag == "ICC_CG2_ASM" || tag == "ICC_OPT1_ASM" || tag == "ICC_OPT2_ASM" ||
           tag == "ICC_LINKED_ASM";
}

bool isClassDField(const std::string& s) {
    if (s == "@NONE") {
        return true;
    }
    if (s.empty() || s.front() == ' ' || s.back() == ' ') {
        return false;
    }
    for (char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '.' || c == '@' || c == '%' || c == '+' || c == '[' || c == ']' || c == ' ' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool isClassCField(const std::string& s) {
    if (s == "@NONE") {
        return true;
    }
    if (s.empty()) {
        return false;
    }
    for (char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == ':' || c == ',' || c == '+' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string canonicalText(const AsmRecord& r) {
    if (r.recKind == "DIR") {
        if (r.field1 == "SECTION") return "section " + r.field2;
        if (r.field1 == "GLOBAL") return "global " + r.field2;
        if (r.field1 == "EXTERN") return "extern " + r.field2;
        return "";
    }
    if (r.recKind == "LBL") {
        return r.field1 + ":";
    }
    if (r.recKind == "INS") {
        if (r.field2 == "@NONE") {
            return r.field3 == "@NONE" ? r.field1 : "";
        }
        return r.field3 == "@NONE" ? r.field1 + " " + r.field2 : r.field1 + " " + r.field2 + ", " + r.field3;
    }
    return "";
}

bool validateModule(const AsmModule& m, const Context& ctx, Violation& out) {
    out = Violation();
    if (!isValidTag(m.format)) {
        return fail(out, -1, "format tag '" + m.format + "' is not a valid assembly tag");
    }
    const bool linked = (m.format == "ICC_LINKED_ASM");

    // ---- Memory map (rule 7) ----
    std::set<std::string> structNames;
    for (const MemStructInfo& s : m.memStructs) {
        if (!isIdentifier(s.structName) || !structNames.insert(s.structName).second) {
            return fail(out, -1, "@MEM_STRUCT name '" + s.structName + "' is not a unique identifier");
        }
        if (!isClassCField(s.fieldLayout) || s.fieldLayout == "@NONE") {
            return fail(out, -1, "@MEM_STRUCT " + s.structName + " FIELD_LAYOUT violates Class C syntax");
        }
        // FIELD_NAME:SLOT_OFFSET:ARCH_BYTE_SIZE tuples, slot f at offset 4*f (ICC 4-byte slots)
        std::set<std::string> fieldNames;
        int index = 0;
        std::size_t start = 0;
        while (start <= s.fieldLayout.size()) {
            std::size_t comma = s.fieldLayout.find(',', start);
            if (comma == std::string::npos) {
                comma = s.fieldLayout.size();
            }
            const std::string tuple = s.fieldLayout.substr(start, comma - start);
            const std::size_t c1 = tuple.find(':');
            const std::size_t c2 = (c1 == std::string::npos) ? std::string::npos : tuple.find(':', c1 + 1);
            int offset = -1;
            int size = -1;
            if (c1 == std::string::npos || c2 == std::string::npos || tuple.find(':', c2 + 1) != std::string::npos ||
                !isIdentifier(tuple.substr(0, c1)) || !parseNonNegative(tuple.substr(c1 + 1, c2 - c1 - 1), offset) ||
                !parseNonNegative(tuple.substr(c2 + 1), size)) {
                return fail(out, -1, "@MEM_STRUCT " + s.structName + " has malformed field tuple '" + tuple + "'");
            }
            if (!fieldNames.insert(tuple.substr(0, c1)).second || offset != 4 * index ||
                (size != 1 && size != 2 && size != 4)) {
                return fail(out, -1, "@MEM_STRUCT " + s.structName + " field '" + tuple +
                                     "' must be unique, at slot offset " + std::to_string(4 * index) +
                                     ", with size 1, 2 or 4");
            }
            ++index;
            start = comma + 1;
        }
        if (s.totalSlotBytes != 4 * index) {
            return fail(out, -1, "@MEM_STRUCT " + s.structName + " TOTAL_SLOT_BYTES " + std::to_string(s.totalSlotBytes) +
                                 " is not 4 * " + std::to_string(index) + " fields");
        }
    }
    std::map<std::string, int> frames;
    for (const MemFuncInfo& f : m.memFuncs) {
        if (!isAsmSymbol(f.funcName) || !frames.emplace(f.funcName, f.stackFrameBytes).second) {
            return fail(out, -1, "@MEM_FUNC name '" + f.funcName + "' is not a unique symbol name");
        }
        if (f.stackFrameBytes < 0 || f.stackFrameBytes % 4 != 0) {
            return fail(out, -1, "@MEM_FUNC " + f.funcName + " STACK_FRAME_BYTES " + std::to_string(f.stackFrameBytes) +
                                 " is not a non-negative multiple of 4");
        }
    }
    std::map<std::string, std::vector<Slot>> slots;
    auto checkSlot = [&](const std::string& what, const std::string& func, int size, int offset, bool isTemp) {
        const auto fr = frames.find(func);
        if (fr == frames.end()) {
            return fail(out, -1, what + " belongs to function '" + func + "' without @MEM_FUNC");
        }
        const bool sizeOk = isTemp ? (size == 1 || size == 2 || size == 4)
                                   : (size == 1 || size == 2 || (size > 0 && size % 4 == 0));
        if (!sizeOk) {
            return fail(out, -1, what + " has invalid ARCH_BYTE_SIZE " + std::to_string(size));
        }
        if (offset % 4 != 0 || offset == 0 || (offset > 0 && offset < 8)) {
            return fail(out, -1, what + " has invalid EBP_OFFSET " + std::to_string(offset));
        }
        if (offset > 0 && (isTemp || size > 4)) {
            return fail(out, -1, what + " cannot live in the parameter area (EBP_OFFSET " + std::to_string(offset) + ")");
        }
        const int bytes = slotBytes(size);
        if (offset < 0 && (offset < -fr->second || offset + bytes > 0)) {
            return fail(out, -1, what + " slot [" + std::to_string(offset) + ", " + std::to_string(offset + bytes) +
                                 ") lies outside the " + std::to_string(fr->second) + "-byte frame of " + func);
        }
        for (const Slot& o : slots[func]) {
            if (offset < o.hi && o.lo < offset + bytes) {
                return fail(out, -1, what + " overlaps " + o.what + " in " + func);
            }
        }
        slots[func].push_back(Slot{offset, offset + bytes, what});
        return true;
    };
    std::set<std::pair<std::string, std::string>> names;
    for (std::size_t i = 0; i < m.memSyms.size(); ++i) {
        const MemSymInfo& s = m.memSyms[i];
        const std::string what = "@MEM_SYM " + std::to_string(s.symId) + " " + s.identName;
        if (s.symId != static_cast<int>(i)) {
            return fail(out, -1, what + ": SYM_IDs must run 0 .. " + std::to_string(m.memSyms.size() - 1));
        }
        if (!isIdentifier(s.identName) || !names.emplace(s.enclosingFunc, s.identName).second) {
            return fail(out, -1, what + ": IDENT_NAME is not a unique identifier of its function");
        }
        if (!checkSlot(what, s.enclosingFunc, s.archByteSize, s.ebpOffset, false)) {
            return false;
        }
    }
    // Section 5.6-B (Phase 5 and Phase 7 resolutions): @MEM_TEMP is present while an
    // IR temporary still occupies a stack slot -- every temporary in .cg1.asm, and the
    // temporaries CodeGen 2 keeps in memory in .cg2.asm and (copied unchanged by
    // Optimizer 2) .opt2.asm. The specification does not define @MEM_TEMP for
    // .opt1.asm or .linked.asm (Phase 8), so it stays rejected there.
    if (!m.memTemps.empty() && m.format != "ICC_CG1_ASM" && m.format != "ICC_CG2_ASM" &&
        m.format != "ICC_OPT2_ASM") {
        return fail(out, -1, "@MEM_TEMP lines are defined only for .cg1.asm, .cg2.asm and .opt2.asm, not for " +
                                 m.format);
    }
    for (const MemTempInfo& t : m.memTemps) {
        const std::string what = "@MEM_TEMP " + t.tempName;
        if (!isTempName(t.tempName) || !names.emplace(t.enclosingFunc, t.tempName).second) {
            return fail(out, -1, what + ": TEMP_NAME is not a unique %t<K> name of its function");
        }
        if (!checkSlot(what, t.enclosingFunc, t.archByteSize, t.ebpOffset, true)) {
            return false;
        }
    }

    // ---- Records: shapes, field syntax, directives, labels (rules 2-6) ----
    if (m.records.empty() || m.records[0].recKind != "DIR" || m.records[0].field1 != "SECTION") {
        return fail(out, 0, "record 0 must be the 'section .text' directive");
    }
    std::map<std::string, std::pair<std::string, std::string>> labels;   // name -> (kind, enclosing function)
    std::vector<std::string> funcOf(m.records.size());
    std::string curFunc;
    std::set<std::string> globals;
    std::set<std::string> externs;
    for (std::size_t i = 0; i < m.records.size(); ++i) {
        const AsmRecord& r = m.records[i];
        const int id = static_cast<int>(i);
        if (r.recId != id) {
            return fail(out, id, "REC_ID " + std::to_string(r.recId) + " is not sequential (expected " +
                                 std::to_string(id) + ")");
        }
        for (const std::string* f : {&r.field1, &r.field2, &r.field3}) {
            if (!isClassDField(*f)) {
                return fail(out, id, "field '" + *f + "' violates Class D syntax");
            }
        }
        if (!isDataType(r.dataType)) {
            return fail(out, id, "DATA_TYPE '" + r.dataType + "' is not a primitive type, khali or @NONE");
        }
        if (r.astNodeId < -1 || (!linked && ctx.totalAstNodes >= 0 && r.astNodeId >= ctx.totalAstNodes)) {
            return fail(out, id, "AST_NODE_ID " + std::to_string(r.astNodeId) + " is not -1 or a node of the .ast");
        }
        const std::string canon = canonicalText(r);
        if (canon.empty() || canon != r.nasmText) {
            return fail(out, id, "NASM text '" + r.nasmText + "' differs from the canonical text '" + canon +
                                 "' rebuilt from the record metadata");
        }
        if (r.recKind == "DIR") {
            if (r.field3 != "@NONE" || r.dataType != "@NONE" || r.astNodeId != -1) {
                return fail(out, id, "a @DIR record carries no operand, DATA_TYPE or AST_NODE_ID");
            }
            if (r.field1 == "SECTION") {
                if (r.field2 != ".text") {
                    return fail(out, id, "SECTION directive must name .text");
                }
            } else if (r.field1 == "GLOBAL" || r.field1 == "EXTERN") {
                if (!isAsmSymbol(r.field2)) {
                    return fail(out, id, r.field1 + " symbol '" + r.field2 + "' is not a symbol name");
                }
                std::set<std::string>& set = (r.field1 == "GLOBAL") ? globals : externs;
                if (!set.insert(r.field2).second) {
                    return fail(out, id, r.field1 + " " + r.field2 + " is declared more than once");
                }
            } else {
                return fail(out, id, "DIR_KIND '" + r.field1 + "' is not SECTION, GLOBAL or EXTERN");
            }
        } else if (r.recKind == "LBL") {
            if (!isAsmSymbol(r.field1) || r.dataType != "@NONE") {
                return fail(out, id, "label '" + r.field1 + "' is not a symbol name (or carries a DATA_TYPE)");
            }
            if (r.field2 == "FUNC_ENTRY") {
                if (r.field3 != r.field1) {
                    return fail(out, id, "FUNC_ENTRY label '" + r.field1 + "' must name itself as ENCLOSING_FUNC");
                }
                curFunc = r.field1;
            } else if (r.field2 == "BRANCH_TARGET") {
                if (curFunc.empty() || r.field3 != curFunc) {
                    return fail(out, id, "BRANCH_TARGET label '" + r.field1 + "' must belong to the enclosing function '" +
                                         curFunc + "'");
                }
            } else {
                return fail(out, id, "LABEL_KIND '" + r.field2 + "' is not FUNC_ENTRY or BRANCH_TARGET");
            }
            if (!labels.emplace(r.field1, std::make_pair(r.field2, r.field3)).second) {
                return fail(out, id, "label '" + r.field1 + "' is defined more than once");
            }
        } else if (r.recKind == "INS") {
            if (curFunc.empty()) {
                return fail(out, id, "instruction lies before every FUNC_ENTRY label");
            }
            if (r.field1 == "@NONE") {
                return fail(out, id, "instruction has no OPCODE");
            }
        } else {
            return fail(out, id, "record kind '" + r.recKind + "' is not DIR, LBL or INS");
        }
        funcOf[i] = curFunc;
    }

    // Jump and call targets (rule 5), directive targets (rule 3)
    for (std::size_t i = 0; i < m.records.size(); ++i) {
        const AsmRecord& r = m.records[i];
        const int id = static_cast<int>(i);
        if (r.recKind != "INS") {
            continue;
        }
        if (isJump(r.field1)) {
            const auto it = labels.find(r.field2);
            if (r.field3 != "@NONE" || it == labels.end() || it->second.first != "BRANCH_TARGET" ||
                it->second.second != funcOf[i]) {
                return fail(out, id, r.field1 + " target '" + r.field2 + "' is not a BRANCH_TARGET label of function '" +
                                     funcOf[i] + "'");
            }
        } else if (r.field1 == "call") {
            const auto it = labels.find(r.field2);
            const bool entry = it != labels.end() && it->second.first == "FUNC_ENTRY";
            if (r.field3 != "@NONE" || (!entry && externs.count(r.field2) == 0)) {
                return fail(out, id, "call target '" + r.field2 + "' is neither a FUNC_ENTRY label nor an EXTERN symbol");
            }
        }
    }
    for (const std::string& g : globals) {
        const auto it = labels.find(g);
        if (it == labels.end() || it->second.first != "FUNC_ENTRY") {
            return fail(out, -1, "GLOBAL " + g + " does not name a FUNC_ENTRY label of this file");
        }
    }
    for (const std::string& e : externs) {
        if (labels.count(e) != 0) {
            return fail(out, -1, "EXTERN " + e + " is defined in this file");
        }
    }
    // Every Citu function has its memory-map line; _start (Phase 8) has no frame
    for (const auto& l : labels) {
        if (l.second.first == "FUNC_ENTRY" && l.first != "_start" && frames.count(l.first) == 0) {
            return fail(out, -1, "function '" + l.first + "' has no @MEM_FUNC line");
        }
    }
    for (const auto& f : frames) {
        const auto it = labels.find(f.first);
        if (it == labels.end() || it->second.first != "FUNC_ENTRY") {
            return fail(out, -1, "@MEM_FUNC " + f.first + " names no FUNC_ENTRY label of this file");
        }
    }
    return true;
}

} // namespace asm_schema
