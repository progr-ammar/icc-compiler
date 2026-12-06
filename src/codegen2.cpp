#include "codegen2.h"

#include <cstddef>
#include <exception>
#include <map>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

#include "asm_reader.h"
#include "asm_schema.h"
#include "asm_writer.h"

// Safety argument for the two eliminations (Section 5.6-E, Phase 5 resolution):
//   * The slot t of an eliminated temporary is accessed exactly twice in the whole
//     function (its store and its reload), so no other record ever reads it.
//   * eax consumer: store and reload are adjacent records of one straight-line
//     block (no label between them, so no other path reaches the reload); after
//     both, eax holds the value either way, and `mov` changes no flag.
//   * ecx consumer: the only record between store and reload is a load into eax
//     from an immediate or an [ebp +/- k] operand. It neither reads nor writes ecx,
//     so moving the value into ecx before it gives ecx the same value it had after
//     the reload, while eax ends with the same loaded value; no flag is involved.
//   * Every other temporary (call arguments, values live across other
//     instructions, calls or divisions, multi-use or unused values) keeps a slot.

namespace {

struct GenError {
    std::string code;
    std::string detail;
};

[[noreturn]] void invariant(const std::string& detail) {
    throw GenError{"FATAL_IO_INVARIANT_VIOLATION", detail};
}

std::string address(int ebpOffset) {
    return ebpOffset >= 0 ? "[ebp + " + std::to_string(ebpOffset) + "]"
                          : "[ebp - " + std::to_string(-ebpOffset) + "]";
}

// A parsed memory operand: "<dword|word|byte> [ebp + k]" or "<...> [ebp - k]",
// the only memory form CodeGen 1 emits (Section 5.6-A5)
struct MemRef {
    std::string size;
    int offset = 0;
};

int sizeBytes(const std::string& size) {
    return size == "dword" ? 4 : size == "word" ? 2 : 1;
}

// Returns true and fills `out` for a memory operand, false for a register or an
// immediate. Any other bracketed form is refused: CodeGen 2 never rewrites or
// reasons about memory it cannot identify exactly.
bool parseMem(const std::string& op, MemRef& out) {
    if (op.find('[') == std::string::npos) {
        return false;
    }
    const std::size_t sp = op.find(' ');
    const std::string size = (sp == std::string::npos) ? op : op.substr(0, sp);
    const std::string rest = (sp == std::string::npos) ? "" : op.substr(sp + 1);
    const bool shape = (size == "dword" || size == "word" || size == "byte") && rest.size() >= 9 &&
                       rest.compare(0, 5, "[ebp ") == 0 && rest.back() == ']' && (rest[5] == '+' || rest[5] == '-') &&
                       rest[6] == ' ';
    const std::string digits = shape ? rest.substr(7, rest.size() - 8) : "";
    if (!shape || digits.empty() || digits.size() > 9 || digits[0] == '0') {
        invariant("unsupported memory operand '" + op + "'");
    }
    int v = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') {
            invariant("unsupported memory operand '" + op + "'");
        }
        v = v * 10 + (c - '0');
    }
    out.size = size;
    out.offset = (rest[5] == '-') ? -v : v;
    return true;
}

std::string formatMem(const MemRef& m) {
    return m.size + " " + address(m.offset);
}

bool isImmediate(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    std::size_t i = (s[0] == '-') ? 1 : 0;
    if (i == s.size()) {
        return false;
    }
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
    }
    return true;
}

bool isDwordSlot(const std::string& op, int slot) {
    MemRef m;
    return parseMem(op, m) && m.size == "dword" && m.offset == slot;
}

// `mov dword [t], eax`
bool isStoreOfEax(const AsmRecord& r, int slot) {
    return r.recKind == "INS" && r.field1 == "mov" && isDwordSlot(r.field2, slot) && r.field3 == "eax";
}

// `mov <reg>, dword [t]`
bool isReload(const AsmRecord& r, const std::string& reg, int slot) {
    return r.recKind == "INS" && r.field1 == "mov" && r.field2 == reg && isDwordSlot(r.field3, slot);
}

// A load of the consumer's other operand into eax (mov / movsx / movzx from an
// immediate or an [ebp +/- k] operand): it neither reads nor writes ecx and sets no flag
bool isPlainEaxLoad(const AsmRecord& r) {
    if (r.recKind != "INS" || r.field2 != "eax") {
        return false;
    }
    if (r.field1 != "mov" && r.field1 != "movsx" && r.field1 != "movzx") {
        return false;
    }
    MemRef m;
    return isImmediate(r.field3) || parseMem(r.field3, m);
}

// "store <what> in %tK" -> "<what>" ("" when the comment has another shape)
std::string storedWhat(const std::string& comment, const std::string& temp) {
    const std::string prefix = "store ";
    const std::string suffix = " in " + temp;
    if (comment.size() > prefix.size() + suffix.size() && comment.compare(0, prefix.size(), prefix) == 0 &&
        comment.compare(comment.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return comment.substr(prefix.size(), comment.size() - prefix.size() - suffix.size());
    }
    return "";
}

std::string listNames(const std::vector<std::string>& names) {
    std::string s;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i > 0) {
            s += (i + 1 == names.size()) ? " and " : ", ";
        }
        s += names[i];
    }
    return s;
}

} // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

bool CodeGen2::generate(const std::string& inputCg1Path) {
    reset();
    AsmReader reader;
    if (!reader.read(inputCg1Path)) {
        return fail(reader.getErrorCode(), reader.getErrorMessage(), false);
    }
    if (reader.getModule().format != "ICC_CG1_ASM") {
        return fail("FATAL_IO_INVARIANT_VIOLATION", "CodeGen 2 reads a .cg1.asm (ICC_CG1_ASM) file, found " +
                                                    reader.getModule().format);
    }
    try {
        transform(reader.getModule());
        asm_schema::Violation v;
        if (!asm_schema::validateModule(module_, asm_schema::Context(), v)) {
            invariant("internal error: generated .cg2.asm violates the .asm schema at record " +
                      std::to_string(v.index) + ": " + v.message);
        }
    } catch (const GenError& e) {
        const std::string source = reader.getModule().source;
        return fail(e.code, (source.empty() ? "" : "in " + source + ": ") + e.detail);
    } catch (const std::exception& ex) {
        return fail("", std::string("Unexpected runtime exception during CodeGen 2: ") + ex.what());
    }
    generated_ = true;
    return true;
}

bool CodeGen2::writeAsm(const std::string& outputAsmPath) {
    if (!generated_) {
        hasError_ = true;
        errorCode_.clear();
        errorMessage_ = "writeAsm() requires a preceding successful generate()";
        return false;
    }
    AsmWriter writer;
    if (!writer.write(outputAsmPath, module_)) {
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

const AsmModule& CodeGen2::getModule() const { return module_; }
const CodeGen2::Stats& CodeGen2::getStats() const { return stats_; }
bool CodeGen2::hasError() const { return hasError_; }
const std::string& CodeGen2::getErrorCode() const { return errorCode_; }
const std::string& CodeGen2::getErrorMessage() const { return errorMessage_; }

void CodeGen2::reset() {
    module_ = AsmModule();
    stats_ = Stats();
    generated_ = false;
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
}

bool CodeGen2::fail(const std::string& code, const std::string& detail, bool decorate) {
    reset();
    hasError_ = true;
    errorCode_ = code;
    errorMessage_ = (decorate && !code.empty()) ? code + " " + detail : detail;
    return false;
}

// ---------------------------------------------------------------------------
// The transformation
// ---------------------------------------------------------------------------

void CodeGen2::transform(const AsmModule& cg1) {
    const std::vector<AsmRecord>& in = cg1.records;
    const std::size_t n = in.size();

    // Enclosing function of every record (the most recent FUNC_ENTRY label)
    std::vector<std::string> funcOf(n);
    std::string cur;
    for (std::size_t i = 0; i < n; ++i) {
        if (in[i].recKind == "LBL" && in[i].field2 == "FUNC_ENTRY") {
            cur = in[i].field1;
        }
        funcOf[i] = cur;
    }

    // Accesses of every temporary slot, by function and EBP offset
    std::map<std::string, std::map<int, std::vector<std::size_t>>> access;
    for (const MemTempInfo& t : cg1.memTemps) {
        access[t.enclosingFunc][t.ebpOffset];
    }
    for (std::size_t i = 0; i < n; ++i) {
        const auto f = access.find(funcOf[i]);
        if (f == access.end() || in[i].recKind != "INS") {
            continue;
        }
        for (const std::string* op : {&in[i].field2, &in[i].field3}) {
            MemRef mref;
            if (parseMem(*op, mref)) {
                const auto slot = f->second.find(mref.offset);
                if (slot != f->second.end()) {
                    slot->second.push_back(i);
                }
            }
        }
    }

    // Decide every temporary (MEM_TEMP order = function order, then %t order)
    std::vector<bool> drop(n, false);
    std::map<std::size_t, AsmRecord> replace;
    std::map<std::size_t, std::string> mergedComment;
    std::vector<MemTempInfo> survivors;
    std::set<std::pair<std::string, int>> eliminatedSlots;   // (function, .cg1.asm offset)
    for (const MemTempInfo& t : cg1.memTemps) {
        const std::vector<std::size_t>& uses = access[t.enclosingFunc][t.ebpOffset];
        const int slot = t.ebpOffset;
        bool eliminated = false;
        if (uses.size() == 2 && isStoreOfEax(in[uses[0]], slot)) {
            const std::size_t s = uses[0];
            const std::size_t l = uses[1];
            if (l == s + 1 && isReload(in[l], "eax", slot)) {
                drop[s] = drop[l] = true;
                const std::string what = storedWhat(in[s].comment, t.tempName);
                const std::string intoPrefix = "store into ";
                if (!what.empty() && l + 1 < n && in[l + 1].recKind == "INS" && !drop[l + 1] &&
                    in[l + 1].comment.compare(0, intoPrefix.size(), intoPrefix) == 0) {
                    mergedComment[l + 1] = "store " + what + " into " + in[l + 1].comment.substr(intoPrefix.size());
                }
                ++stats_.eliminatedEax;
                eliminated = true;
            } else if (l == s + 2 && isReload(in[l], "ecx", slot) && isPlainEaxLoad(in[s + 1]) && !drop[s + 1] &&
                       replace.count(s + 1) == 0) {
                AsmRecord mv = in[s];
                mv.field2 = "ecx";
                mv.field3 = "eax";
                const std::string what = storedWhat(in[s].comment, t.tempName);
                mv.comment = "keep " + (what.empty() ? t.tempName : what) + " in ecx";
                replace[s] = mv;
                drop[l] = true;
                ++stats_.eliminatedEcx;
                eliminated = true;
            }
        }
        if (eliminated) {
            eliminatedSlots.insert(std::make_pair(t.enclosingFunc, t.ebpOffset));
        } else {
            survivors.push_back(t);
            ++stats_.retained;
        }
    }

    // Compact the surviving slots directly below each function's locals
    std::map<std::string, int> localsBottom;
    for (const MemFuncInfo& f : cg1.memFuncs) {
        localsBottom[f.funcName] = 0;
    }
    for (const MemSymInfo& s : cg1.memSyms) {
        if (s.ebpOffset < 0 && s.ebpOffset < localsBottom[s.enclosingFunc]) {
            localsBottom[s.enclosingFunc] = s.ebpOffset;
        }
    }
    std::map<std::string, int> frameOf = localsBottom;      // becomes the lowest slot offset
    std::map<std::string, std::map<int, int>> remap;          // function -> old offset -> new offset
    for (MemTempInfo& t : survivors) {
        int& low = frameOf[t.enclosingFunc];
        low -= 4;
        remap[t.enclosingFunc][t.ebpOffset] = low;
        t.ebpOffset = low;
    }

    module_.format = "ICC_CG2_ASM";
    module_.source = cg1.source;
    module_.memStructs = cg1.memStructs;
    module_.memSyms = cg1.memSyms;
    module_.memTemps = survivors;
    for (const MemFuncInfo& f : cg1.memFuncs) {
        module_.memFuncs.push_back(MemFuncInfo{f.funcName, -frameOf[f.funcName]});
    }

    for (std::size_t i = 0; i < n; ++i) {
        if (drop[i]) {
            continue;
        }
        AsmRecord r = replace.count(i) ? replace[i] : in[i];
        if (mergedComment.count(i)) {
            r.comment = mergedComment[i];
        }
        if (r.recKind == "INS") {
            const auto rm = remap.find(funcOf[i]);
            for (std::string* op : {&r.field2, &r.field3}) {
                MemRef mref;
                if (!parseMem(*op, mref)) {
                    continue;
                }
                if (eliminatedSlots.count(std::make_pair(funcOf[i], mref.offset)) != 0) {
                    invariant("record " + std::to_string(in[i].recId) + " still references the eliminated slot " + *op);
                }
                if (rm != remap.end() && rm->second.count(mref.offset) != 0) {
                    mref.offset = rm->second.at(mref.offset);
                    *op = formatMem(mref);
                }
            }
        }
        // Prologue `sub esp, N` follows the new frame size (omitted when N = 0)
        if (r.recKind == "INS" && r.field1 == "sub" && r.field2 == "esp") {
            const int frame = -frameOf[funcOf[i]];
            if (frame == 0) {
                continue;
            }
            r.field3 = std::to_string(frame);
            std::vector<std::string> names;
            for (const MemSymInfo& s : module_.memSyms) {
                if (s.enclosingFunc == funcOf[i] && s.ebpOffset < 0) {
                    names.push_back(s.identName);
                }
            }
            for (const MemTempInfo& t : module_.memTemps) {
                if (t.enclosingFunc == funcOf[i]) {
                    names.push_back(t.tempName);
                }
            }
            r.comment = "allocate " + listNames(names);
        }
        r.recId = static_cast<int>(module_.records.size());
        r.nasmText = asm_schema::canonicalText(r);
        module_.records.push_back(r);
    }

    // Self-check: every function's @MEM_FUNC equals its prologue, and no access
    // reaches below the frame (i.e. below esp after the prologue)
    std::map<std::string, int> subEsp;
    std::string fn;
    for (const AsmRecord& r : module_.records) {
        if (r.recKind == "LBL" && r.field2 == "FUNC_ENTRY") {
            fn = r.field1;
        }
        if (r.recKind != "INS") {
            continue;
        }
        if (r.field1 == "sub" && r.field2 == "esp") {
            subEsp[fn] = std::stoi(r.field3);
        }
        for (const std::string* op : {&r.field2, &r.field3}) {
            MemRef mref;
            if (!parseMem(*op, mref)) {
                continue;
            }
            // Every access must lie inside a slot that the new memory map declares for
            // this function: a parameter, a local (structs included) or a surviving
            // temporary. This also proves that no obsolete .cg1.asm offset survived.
            const int lo = mref.offset;
            const int hi = mref.offset + sizeBytes(mref.size);
            bool inside = false;
            for (const MemSymInfo& sy : module_.memSyms) {
                const int bytes = sy.archByteSize < 4 ? 4 : sy.archByteSize;
                inside = inside || (sy.enclosingFunc == fn && lo >= sy.ebpOffset && hi <= sy.ebpOffset + bytes);
            }
            for (const MemTempInfo& t : module_.memTemps) {
                inside = inside || (t.enclosingFunc == fn && lo >= t.ebpOffset && hi <= t.ebpOffset + 4);
            }
            if (!inside) {
                invariant("record " + std::to_string(r.recId) + " accesses " + *op +
                          ", which is not inside a declared slot of " + fn);
            }
            for (const MemFuncInfo& f : module_.memFuncs) {
                if (f.funcName == fn && lo < 0 && -lo > f.stackFrameBytes) {
                    invariant("record " + std::to_string(r.recId) + " accesses " + *op + " below the " +
                              std::to_string(f.stackFrameBytes) + "-byte frame of " + fn);
                }
            }
        }
    }
    for (const MemFuncInfo& f : module_.memFuncs) {
        const auto it = subEsp.find(f.funcName);
        const int prologue = (it == subEsp.end()) ? 0 : it->second;
        if (prologue != f.stackFrameBytes) {
            invariant("@MEM_FUNC " + f.funcName + " is " + std::to_string(f.stackFrameBytes) +
                      " bytes but the prologue reserves " + std::to_string(prologue));
        }
    }
}
