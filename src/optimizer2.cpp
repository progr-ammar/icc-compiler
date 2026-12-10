#include "optimizer2.h"

#include <cstddef>
#include <exception>
#include <map>
#include <sstream>

#include "asm_reader.h"
#include "asm_schema.h"
#include "asm_writer.h"

namespace {

struct OptError {
    std::string code;
    std::string detail;
};

[[noreturn]] void invariant(const std::string& detail) {
    throw OptError{"FATAL_IO_INVARIANT_VIOLATION", detail};
}

// ---------------------------------------------------------------------------
// Backward liveness of ecx, edx and EFLAGS (the only state the rewrites remove
// or redefine). eax, ebx, ebp, esp and memory are never made dead by a rewrite.
// ---------------------------------------------------------------------------
enum : unsigned { kEcx = 1u, kEdx = 2u, kFlags = 4u, kAll = 7u };

unsigned regBit(const std::string& op) {
    if (op == "ecx" || op == "cx" || op == "cl") return kEcx;
    if (op == "edx" || op == "dx" || op == "dl") return kEdx;
    return 0u;
}

bool isFull(const std::string& op) {
    return op == "ecx" || op == "edx";
}

struct UseDef {
    unsigned use = 0;
    unsigned def = 0;
};

// Writes to a whole register define it; writes to ax/cx/dx/al keep the upper bits,
// so they also read the register (conservative)
void writeTo(UseDef& ud, const std::string& op) {
    const unsigned b = regBit(op);
    if (isFull(op)) {
        ud.def |= b;
    } else {
        ud.use |= b;
        ud.def |= b;
    }
}

UseDef effect(const AsmRecord& r) {
    UseDef ud;
    if (r.recKind != "INS") {
        return ud;
    }
    const std::string& op = r.field1;
    const std::string& a = r.field2;
    const std::string& b = r.field3;
    if (op == "mov") {
        ud.use |= regBit(b);
        writeTo(ud, a);
    } else if (op == "movsx" || op == "movzx") {
        ud.use |= regBit(b);
        writeTo(ud, a);
    } else if (op == "add" || op == "sub" || op == "imul") {
        ud.use |= regBit(a) | regBit(b);
        writeTo(ud, a);
        ud.def |= kFlags;
    } else if (op == "xor") {
        if (a == b && isFull(a)) {
            ud.def |= regBit(a);        // xor r, r does not depend on r
        } else {
            ud.use |= regBit(a) | regBit(b);
            writeTo(ud, a);
        }
        ud.def |= kFlags;
    } else if (op == "shl" || op == "shr" || op == "sar") {
        ud.use |= regBit(a) | regBit(b);
        writeTo(ud, a);
        ud.def |= kFlags;
    } else if (op == "cdq") {
        ud.def |= kEdx;
    } else if (op == "cwd") {
        ud.use |= kEdx;
        ud.def |= kEdx;
    } else if (op == "cwde") {
        // eax only
    } else if (op == "div" || op == "idiv") {
        ud.use |= regBit(a) | kEdx;
        ud.def |= kEdx | kFlags;
    } else if (op == "cmp") {
        ud.use |= regBit(a) | regBit(b);
        ud.def |= kFlags;
    } else if (op.compare(0, 3, "set") == 0) {
        ud.use |= kFlags;
    } else if (op == "je") {
        ud.use |= kFlags;
    } else if (op == "jmp") {
        // control flow only
    } else if (op == "push") {
        ud.use |= regBit(a);
    } else if (op == "pop") {
        writeTo(ud, a);
    } else if (op == "call") {
        ud.def |= kEcx | kEdx | kFlags;   // caller-saved registers and flags are clobbered
    } else if (op == "ret") {
        // only eax (not tracked) is live at a return
    } else {
        ud.use = kAll;                    // unknown instruction: assume it reads everything
    }
    return ud;
}

// liveOut[i]: tracked state that may still be read after record i
std::vector<unsigned> liveness(const std::vector<AsmRecord>& body) {
    const std::size_t n = body.size();
    std::map<std::string, std::size_t> label;
    for (std::size_t i = 0; i < n; ++i) {
        if (body[i].recKind == "LBL") {
            label[body[i].field1] = i;
        }
    }
    std::vector<std::vector<std::size_t>> succ(n);
    for (std::size_t i = 0; i < n; ++i) {
        const AsmRecord& r = body[i];
        const bool isIns = r.recKind == "INS";
        if (isIns && (r.field1 == "jmp" || r.field1 == "je")) {
            const auto t = label.find(r.field2);
            if (t == label.end()) {
                invariant("jump to a label outside its function: " + r.nasmText);
            }
            succ[i].push_back(t->second);
            if (r.field1 == "je" && i + 1 < n) {
                succ[i].push_back(i + 1);
            }
        } else if (isIns && r.field1 == "ret") {
            // no successor
        } else if (i + 1 < n) {
            succ[i].push_back(i + 1);
        }
    }
    std::vector<UseDef> ud(n);
    for (std::size_t i = 0; i < n; ++i) {
        ud[i] = effect(body[i]);
    }
    std::vector<unsigned> in(n, 0u);
    std::vector<unsigned> out(n, 0u);
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t k = n; k-- > 0;) {
            unsigned o = 0u;
            for (std::size_t t : succ[k]) {
                o |= in[t];
            }
            const unsigned i2 = ud[k].use | (o & ~ud[k].def);
            if (o != out[k] || i2 != in[k]) {
                out[k] = o;
                in[k] = i2;
                changed = true;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
bool parseImm(const std::string& s, long long& v) {
    if (s.empty()) return false;
    std::size_t i = (s[0] == '-') ? 1 : 0;
    if (i == s.size() || s.size() > 12) return false;
    for (std::size_t k = i; k < s.size(); ++k) {
        if (s[k] < '0' || s[k] > '9') return false;
    }
    v = std::stoll(s);
    return true;
}

// k such that v == 2^k, or -1
int log2Exact(long long v) {
    if (v <= 0 || (v & (v - 1)) != 0) return -1;
    int k = 0;
    while ((1LL << k) != v) ++k;
    return k;
}

bool isIns(const AsmRecord& r, const char* op) {
    return r.recKind == "INS" && r.field1 == op;
}

bool isMov(const AsmRecord& r, const std::string& a, const std::string& b) {
    return isIns(r, "mov") && r.field2 == a && r.field3 == b;
}

struct MemRef {
    std::string size;
    int offset = 0;
};

// "<dword|word|byte> [ebp +/- k]" only
bool parseMem(const std::string& op, MemRef& out) {
    const std::size_t sp = op.find(' ');
    if (op.find('[') == std::string::npos || sp == std::string::npos) return false;
    const std::string size = op.substr(0, sp);
    const std::string rest = op.substr(sp + 1);
    if ((size != "dword" && size != "word" && size != "byte") || rest.size() < 9 || rest.compare(0, 5, "[ebp ") != 0 ||
        rest.back() != ']' || (rest[5] != '+' && rest[5] != '-') || rest[6] != ' ') {
        return false;
    }
    long long v = 0;
    if (!parseImm(rest.substr(7, rest.size() - 8), v) || v < 0) return false;
    out.size = size;
    out.offset = static_cast<int>(rest[5] == '-' ? -v : v);
    return true;
}

int sizeBytes(const std::string& size) {
    return size == "dword" ? 4 : size == "word" ? 2 : 1;
}

bool mentions(const AsmRecord& r, const std::string& reg) {
    return r.field2 == reg || r.field3 == reg;
}

AsmRecord makeIns(const std::string& op, const std::string& a, const std::string& b, const std::string& dt, int node,
                  const std::string& comment) {
    AsmRecord r;
    r.recKind = "INS";
    r.field1 = op;
    r.field2 = a;
    r.field3 = b;
    r.dataType = dt;
    r.astNodeId = node;
    r.comment = comment;
    return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

bool Optimizer2::optimize(const std::string& inputPath) {
    reset();
    AsmReader reader;
    if (!reader.read(inputPath)) {
        return fail(reader.getErrorCode(), reader.getErrorMessage(), false);
    }
    const AsmModule& in = reader.getModule();
    if (in.format != "ICC_CG2_ASM" && in.format != "ICC_OPT2_ASM") {
        return fail("FATAL_IO_INVARIANT_VIOLATION",
                    "Optimizer 2 reads a .cg2.asm (ICC_CG2_ASM) file, found " + in.format);
    }
    try {
        module_ = in;
        module_.format = "ICC_OPT2_ASM";
        module_.records.clear();
        std::size_t i = 0;
        const std::vector<AsmRecord>& recs = in.records;
        while (i < recs.size()) {
            if (!(recs[i].recKind == "LBL" && recs[i].field2 == "FUNC_ENTRY")) {
                module_.records.push_back(recs[i++]);
                continue;
            }
            std::size_t e = i + 1;
            while (e < recs.size() && recs[e].recKind != "DIR" &&
                   !(recs[e].recKind == "LBL" && recs[e].field2 == "FUNC_ENTRY")) {
                ++e;
            }
            std::vector<AsmRecord> body(recs.begin() + static_cast<long>(i), recs.begin() + static_cast<long>(e));
            const std::string func = recs[i].field1;
            while (shiftPass(body)) {
            }
            while (forwardPass(body, func)) {
            }
            while (xorPass(body)) {
            }
            promotePass(body, func);
            module_.records.insert(module_.records.end(), body.begin(), body.end());
            i = e;
        }
        for (std::size_t k = 0; k < module_.records.size(); ++k) {
            module_.records[k].recId = static_cast<int>(k);
            module_.records[k].nasmText = asm_schema::canonicalText(module_.records[k]);
        }
        asm_schema::Violation v;
        if (!asm_schema::validateModule(module_, asm_schema::Context(), v)) {
            invariant("internal error: optimized assembly violates the .asm schema at record " +
                      std::to_string(v.index) + ": " + v.message);
        }
        // The frame is never changed: @MEM_FUNC still equals every prologue's sub esp
        std::string fn;
        std::map<std::string, int> sub;
        for (const AsmRecord& r : module_.records) {
            if (r.recKind == "LBL" && r.field2 == "FUNC_ENTRY") fn = r.field1;
            if (isIns(r, "sub") && r.field2 == "esp") sub[fn] = std::stoi(r.field3);
        }
        for (const MemFuncInfo& f : module_.memFuncs) {
            if ((sub.count(f.funcName) ? sub[f.funcName] : 0) != f.stackFrameBytes) {
                invariant("@MEM_FUNC " + f.funcName + " no longer equals its prologue");
            }
        }
    } catch (const OptError& e) {
        return fail(e.code, (in.source.empty() ? "" : "in " + in.source + ": ") + e.detail);
    } catch (const std::exception& ex) {
        return fail("", std::string("Unexpected runtime exception during Optimizer 2: ") + ex.what());
    }
    optimized_ = true;
    return true;
}

bool Optimizer2::writeAsm(const std::string& outputPath) {
    if (!optimized_) {
        hasError_ = true;
        errorCode_.clear();
        errorMessage_ = "writeAsm() requires a preceding successful optimize()";
        return false;
    }
    AsmWriter writer;
    if (!writer.write(outputPath, module_)) {
        hasError_ = true;
        errorCode_ = writer.getErrorCode();
        errorMessage_ = writer.getErrorMessage();
        return false;
    }
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
    return true;
}

const AsmModule& Optimizer2::getModule() const { return module_; }
const Optimizer2::Stats& Optimizer2::getStats() const { return stats_; }
bool Optimizer2::hasError() const { return hasError_; }
const std::string& Optimizer2::getErrorCode() const { return errorCode_; }
const std::string& Optimizer2::getErrorMessage() const { return errorMessage_; }

void Optimizer2::reset() {
    module_ = AsmModule();
    stats_ = Stats();
    optimized_ = false;
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
}

bool Optimizer2::fail(const std::string& code, const std::string& detail, bool decorate) {
    reset();
    hasError_ = true;
    errorCode_ = code;
    errorMessage_ = (decorate && !code.empty()) ? code + " " + detail : detail;
    return false;
}

// ---------------------------------------------------------------------------
// Rules 1-3: multiplication / unsigned division by 2^k
// ---------------------------------------------------------------------------
bool Optimizer2::shiftPass(std::vector<AsmRecord>& body) {
    const std::vector<unsigned> live = liveness(body);
    for (std::size_t i = 0; i + 1 < body.size(); ++i) {
        long long imm = 0;
        if (!(isIns(body[i], "mov") && body[i].field2 == "ecx" && parseImm(body[i].field3, imm))) {
            continue;
        }
        const int k = log2Exact(imm);
        if (k < 1) {
            continue;   // k = 0 (multiplier / divisor 1), negative or not a power of two
        }
        const AsmRecord& m = body[i + 1];
        const std::string& dt = m.dataType;
        // Rules 1-2: mov ecx, 2^k ; imul eax, ecx  |  imul ax, cx ; (movzx eax, ax | cwde)
        const bool wide = isIns(m, "imul") && m.field2 == "eax" && m.field3 == "ecx" && (dt == "int32" || dt == "uint32");
        const bool narrow = isIns(m, "imul") && m.field2 == "ax" && m.field3 == "cx" && i + 2 < body.size() &&
                            ((dt == "uint16" && isIns(body[i + 2], "movzx") && body[i + 2].field2 == "eax" &&
                              body[i + 2].field3 == "ax") ||
                             (dt == "int16" && isIns(body[i + 2], "cwde")));
        if ((wide && k <= 31) || (narrow && k <= 15)) {
            if ((live[i + 1] & (kEcx | kFlags)) != 0u) {
                continue;   // ecx or EFLAGS still read later
            }
            const std::string sign = (dt == "uint32" || dt == "uint16") ? "unsigned" : "signed";
            AsmRecord shl = makeIns("shl", wide ? "eax" : "ax", std::to_string(k), dt, m.astNodeId,
                                    sign + " multiply by " + std::to_string(imm) + " via shift");
            body[i + 1] = shl;
            body.erase(body.begin() + static_cast<long>(i));
            ++stats_.mulShifts;
            return true;
        }
        // Rule 3: mov ecx, 2^k ; xor edx, edx ; div ecx  |  xor dx, dx ; div cx ; movzx eax, ax
        if (i + 2 < body.size()) {
            const AsmRecord& z = body[i + 1];
            const AsmRecord& d = body[i + 2];
            const bool div32 = isIns(z, "xor") && z.field2 == "edx" &&
                               z.field3 == "edx" && isIns(d, "div") && d.field2 == "ecx" && d.dataType == "uint32";
            const bool div16 = isIns(z, "xor") && z.field2 == "dx" && z.field3 == "dx" && isIns(d, "div") &&
                               d.field2 == "cx" && d.dataType == "uint16" && i + 3 < body.size() &&
                               isIns(body[i + 3], "movzx") && body[i + 3].field2 == "eax" && body[i + 3].field3 == "ax";
            if ((div32 && k <= 31) || (div16 && k <= 15)) {
                if ((live[i + 2] & (kEcx | kEdx | kFlags)) != 0u) {
                    continue;   // the remainder, ecx or EFLAGS are still read later
                }
                AsmRecord shr = makeIns("shr", div32 ? "eax" : "ax", std::to_string(k), d.dataType, d.astNodeId,
                                        "unsigned divide by " + std::to_string(imm) + " via shift");
                body[i + 2] = shr;
                body.erase(body.begin() + static_cast<long>(i), body.begin() + static_cast<long>(i) + 2);
                ++stats_.divShifts;
                return true;
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Rule 4: mov dword [m], r ; mov r, dword [m]  ->  mov dword [m], r
// ---------------------------------------------------------------------------
bool Optimizer2::forwardPass(std::vector<AsmRecord>& body, const std::string& func) {
    for (std::size_t i = 0; i + 1 < body.size(); ++i) {
        const AsmRecord& st = body[i];
        const AsmRecord& ld = body[i + 1];
        MemRef m;
        if (!(isIns(st, "mov") && parseMem(st.field2, m) && m.size == "dword" && st.field3.size() == 3 &&
              st.field3[0] == 'e')) {
            continue;
        }
        if (!(isIns(ld, "mov") && ld.field2 == st.field3 && ld.field3 == st.field2)) {
            continue;
        }
        // Name of the slot: what the store's own comment names ("... into <name>"), else
        // the symbol or temporary at that offset, else the one covering it
        std::string name;
        const std::size_t into = st.comment.rfind(" into ");
        if (into != std::string::npos && into + 6 < st.comment.size()) {
            name = st.comment.substr(into + 6);
        } else if (st.comment.compare(0, 5, "into ") == 0) {
            name = st.comment.substr(5);
        }
        for (const MemSymInfo& s : module_.memSyms) {
            if (!name.empty()) break;
            if (s.enclosingFunc == func && s.ebpOffset == m.offset) name = s.identName;
        }
        for (const MemTempInfo& t : module_.memTemps) {
            if (name.empty() && t.enclosingFunc == func && t.ebpOffset == m.offset) name = t.tempName;
        }
        for (const MemSymInfo& s : module_.memSyms) {
            const int bytes = s.archByteSize < 4 ? 4 : s.archByteSize;
            if (name.empty() && s.enclosingFunc == func && m.offset >= s.ebpOffset && m.offset < s.ebpOffset + bytes) {
                name = s.identName;
            }
        }
        if (name.empty()) {
            name = st.field2;
        }
        std::string what = ld.comment;
        if (what.compare(0, 5, "load ") == 0) {
            what = what.substr(5);
            if (what == name) {
                what.clear();
            } else if (what.size() > name.size() + 1 &&
                       what.compare(what.size() - name.size() - 1, name.size() + 1, " " + name) == 0) {
                what = what.substr(0, what.size() - name.size() - 1);
            }
        } else {
            what.clear();
        }
        if (what.empty()) {
            what = "value";
        }
        body[i].comment = "store into " + name + "; " + st.field3 + " already holds the " + what;
        body.erase(body.begin() + static_cast<long>(i) + 1);
        ++stats_.forwarded;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Rule 5: mov reg, 0 -> xor reg, reg where EFLAGS are dead
// ---------------------------------------------------------------------------
bool Optimizer2::xorPass(std::vector<AsmRecord>& body) {
    const std::vector<unsigned> live = liveness(body);
    for (std::size_t i = 0; i < body.size(); ++i) {
        AsmRecord& r = body[i];
        if (isIns(r, "mov") && r.field3 == "0" && (r.field2 == "eax" || r.field2 == "ecx" || r.field2 == "edx") &&
            (live[i] & kFlags) == 0u) {
            r.field1 = "xor";
            r.field3 = r.field2;
            r.comment = "zero " + r.field2 + " via xor (" + r.comment + ")";
            ++stats_.xorZeroed;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Rule 6: conservative 32-bit loop-counter promotion to ebx
// ---------------------------------------------------------------------------
void Optimizer2::promotePass(std::vector<AsmRecord>& body, const std::string& func) {
    // .cg2.asm cannot tell a one-field 4-byte struct from a 32-bit scalar
    for (const MemStructInfo& s : module_.memStructs) {
        if (s.totalSlotBytes == 4) {
            return;
        }
    }
    // A function that already uses ebx is left alone (this also makes the pass idempotent)
    for (const AsmRecord& r : body) {
        if (r.recKind == "INS" && (mentions(r, "ebx") || mentions(r, "bx") || mentions(r, "bl"))) {
            return;
        }
    }
    // Loops: a label and a later jmp back to it
    std::map<std::string, std::size_t> label;
    std::vector<std::pair<std::size_t, std::size_t>> loops;
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (body[i].recKind == "LBL") {
            label[body[i].field1] = i;
        }
        if (isIns(body[i], "jmp")) {
            const auto t = label.find(body[i].field2);
            if (t != label.end() && t->second < i) {
                loops.push_back(std::make_pair(t->second, i));
            }
        }
    }
    if (loops.empty()) {
        return;
    }
    int bestId = -1;
    int bestOffset = 0;
    std::string bestName;
    int bestLoopRefs = 0;
    for (const MemSymInfo& s : module_.memSyms) {
        if (s.enclosingFunc != func || s.archByteSize != 4 || s.ebpOffset >= 0) {
            continue;
        }
        bool ok = true;
        int loopRefs = 0;
        for (std::size_t i = 0; i < body.size() && ok; ++i) {
            const AsmRecord& r = body[i];
            if (r.recKind != "INS") {
                continue;
            }
            for (int slot = 0; slot < 2 && ok; ++slot) {
                const std::string& op = slot == 0 ? r.field2 : r.field3;
                const std::string& other = slot == 0 ? r.field3 : r.field2;
                if (op.find('[') == std::string::npos) {
                    continue;
                }
                MemRef m;
                if (!parseMem(op, m)) {
                    ok = false;   // an operand form this pass does not understand
                    break;
                }
                const int lo = m.offset;
                const int hi = m.offset + sizeBytes(m.size);
                if (hi <= s.ebpOffset || lo >= s.ebpOffset + 4) {
                    continue;     // another slot
                }
                const bool exact = m.size == "dword" && m.offset == s.ebpOffset && r.field1 == "mov" &&
                                   (other == "eax" || other == "ecx" || other == "edx");
                if (!exact) {
                    ok = false;
                    break;
                }
                for (const auto& l : loops) {
                    if (i > l.first && i < l.second) {
                        ++loopRefs;
                        break;
                    }
                }
            }
        }
        if (ok && loopRefs > bestLoopRefs) {
            bestId = s.symId;
            bestOffset = s.ebpOffset;
            bestName = s.identName;
            bestLoopRefs = loopRefs;
        }
    }
    if (bestId < 0) {
        return;
    }
    const std::string slot = "dword [ebp - " + std::to_string(-bestOffset) + "]";
    std::vector<AsmRecord> out;
    bool pushed = false;
    for (std::size_t i = 0; i < body.size(); ++i) {
        AsmRecord r = body[i];
        if (r.recKind == "INS" && (r.field2 == slot || r.field3 == slot)) {
            if (r.field2 == slot) r.field2 = "ebx";
            if (r.field3 == slot) r.field3 = "ebx";
            r.comment += " (" + bestName + " in ebx)";
            if (r.field1 == "mov" && r.field2 == "ebx" && r.field3 == "ebx") {
                continue;   // a no-op mov ebx, ebx
            }
        }
        if (isMov(r, "esp", "ebp")) {
            out.push_back(makeIns("pop", "ebx", "@NONE", "@NONE", r.astNodeId, "restore callee-saved ebx"));
        }
        out.push_back(r);
        // push ebx right after sub esp, N -- or after mov ebp, esp when the frame is empty
        const bool isSub = isIns(r, "sub") && r.field2 == "esp";
        const bool isFrame = isMov(r, "ebp", "esp") && !(i + 1 < body.size() && isIns(body[i + 1], "sub") &&
                                                         body[i + 1].field2 == "esp");
        if (!pushed && (isSub || isFrame)) {
            out.push_back(makeIns("push", "ebx", "@NONE", "@NONE", r.astNodeId,
                                  "save callee-saved ebx (" + bestName + " lives in ebx)"));
            pushed = true;
        }
    }
    if (!pushed) {
        invariant("function " + func + " has no prologue to save ebx in");
    }
    body.swap(out);
    ++stats_.promoted;
    stats_.promotedNames.push_back(func + ":" + bestName);
}
