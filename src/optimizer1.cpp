#include "optimizer1.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <sstream>
#include <utility>

#include "ir_reader.h"
#include "ir_schema.h"
#include "ir_writer.h"
#include "sym_reader.h"

// Opcode classification used by every pass (Section 5.5 "Pure means ..." and
// Section 3.4 rule 3):
//   pure value computations  ASSIGN, ADD, SUB, MUL, CMP_*, FIELD_LOAD
//                            -> may be folded / removed when their result is unused
//   program-visible stores   ASSIGN to a symbol, FIELD_STORE
//                            -> removed only when the local is never read
//   never removed if reachable, never folded
//                            DIV (may fault with #DE), CALL, CALL_VOID (callee
//                            behaviour), PARAM (part of a call), RET, RET_VOID
//   control flow             LABEL, JMP, JMP_FALSE (block boundaries)
//   function frame           FUNC_BEGIN, FUNC_END (never touched)

namespace {

struct OptError {
    std::string code;
    std::string detail;
};

[[noreturn]] void invariant(const std::string& detail) {
    throw OptError{"FATAL_IO_INVARIANT_VIOLATION", detail};
}

bool isTemp(const std::string& s) { return s.compare(0, 2, "%t") == 0; }
bool isSym(const std::string& s) { return s.compare(0, 4, "sym:") == 0; }
bool isLit(const std::string& s) { return s.compare(0, 4, "lit:") == 0; }
bool isVar(const std::string& s) { return isTemp(s) || isSym(s); }
long long litValue(const std::string& s) { return std::stoll(s.substr(4)); }
std::string lit(long long v) { return "lit:" + std::to_string(v); }

bool isArith(const std::string& op) { return op == "ADD" || op == "SUB" || op == "MUL"; }
bool isCmp(const std::string& op) { return op.compare(0, 4, "CMP_") == 0; }
bool isJump(const std::string& op) { return op == "JMP" || op == "JMP_FALSE"; }
bool endsBlock(const std::string& op) { return isJump(op) || op == "RET" || op == "RET_VOID"; }

// Pure value computations (Section 5.5): removable when their temporary is unused
bool isPureValue(const std::string& op) {
    return op == "ASSIGN" || isArith(op) || isCmp(op) || op == "FIELD_LOAD";
}

// The value a DATA_TYPE holds for a bit pattern: two's-complement truncation to the
// exact width and signedness (Section 3.4 rule 3), without host signed overflow
long long normalize(uint64_t bits, const std::string& t) {
    if (t == "int32" || t == "uint32") {
        const uint64_t v = bits & 0xFFFFFFFFull;
        return (t == "uint32" || v < 0x80000000ull) ? static_cast<long long>(v)
                                                    : static_cast<long long>(v) - 0x100000000LL;
    }
    if (t == "int16" || t == "uint16") {
        const uint64_t v = bits & 0xFFFFull;
        return (t == "uint16" || v < 0x8000ull) ? static_cast<long long>(v) : static_cast<long long>(v) - 0x10000LL;
    }
    if (t == "char") {
        return static_cast<long long>(bits & 0xFFull);
    }
    if (t == "BOOL_COND") {
        return bits != 0 ? 1 : 0;
    }
    invariant("no arithmetic width for DATA_TYPE '" + t + "'");
}

long long normalizeValue(long long v, const std::string& t) {
    return normalize(static_cast<uint64_t>(v), t);   // conversion to unsigned is modulo 2^64
}

// ADD / SUB / MUL with the result truncated to DATA_TYPE: the modular result of the
// unoptimized program (Section 3.4 rule 3). DIV is never folded.
long long foldArith(const std::string& op, const std::string& t, long long a, long long b) {
    const uint64_t ua = static_cast<uint64_t>(normalizeValue(a, t));
    const uint64_t ub = static_cast<uint64_t>(normalizeValue(b, t));
    uint64_t r = 0;
    if (op == "ADD") r = ua + ub;
    else if (op == "SUB") r = ua - ub;
    else r = ua * ub;
    return normalize(r, t);
}

// Comparisons use the signedness and width of DATA_TYPE (Section 5.5 opcode table):
// after normalization the mathematical order of the values is exactly that order
long long foldCmp(const std::string& op, const std::string& t, long long a, long long b) {
    const long long x = normalizeValue(a, t);
    const long long y = normalizeValue(b, t);
    bool r = false;
    if (op == "CMP_LT") r = x < y;
    else if (op == "CMP_GT") r = x > y;
    else if (op == "CMP_EQ") r = x == y;
    else if (op == "CMP_NE") r = x != y;
    else if (op == "CMP_LE") r = x <= y;
    else r = x >= y;
    return r ? 1 : 0;
}

// Constants known at a program point: absent key = not a constant (conservative).
// The meet of two paths keeps only the constants on which both agree.
using State = std::map<std::string, long long>;

State meet(const State& a, const State& b) {
    State out;
    for (const auto& kv : a) {
        const auto it = b.find(kv.first);
        if (it != b.end() && it->second == kv.second) {
            out.insert(kv);
        }
    }
    return out;
}

bool known(const State& s, const std::string& op, long long& v) {
    if (isLit(op)) {
        v = litValue(op);
        return true;
    }
    const auto it = s.find(op);
    if (it == s.end()) {
        return false;
    }
    v = it->second;
    return true;
}

// The effect of one instruction on the known constants
void transfer(State& s, const IRInstruction& in) {
    const std::string& op = in.opcode;
    if (!isVar(in.dest) || op == "FIELD_STORE") {
        return;   // labels, jumps, PARAM, RET, FIELD_STORE (struct, not a scalar), FUNC_*
    }
    long long a = 0;
    long long b = 0;
    const bool ka = known(s, in.arg1, a);
    const bool kb = known(s, in.arg2, b);
    if (op == "ASSIGN" && ka) {
        s[in.dest] = normalizeValue(a, in.dataType);
    } else if (isArith(op) && ka && kb) {
        s[in.dest] = foldArith(op, in.dataType, a, b);
    } else if (op == "MUL" && ((ka && normalizeValue(a, in.dataType) == 0) || (kb && normalizeValue(b, in.dataType) == 0))) {
        s[in.dest] = 0;   // x * 0 (Section 5.5 algebraic identity); x has no side effect
    } else if (isCmp(op) && ka && kb) {
        s[in.dest] = foldCmp(op, in.dataType, a, b);
    } else {
        s.erase(in.dest);  // DIV, FIELD_LOAD, CALL results and non-constant values
    }
}

// Basic blocks of one function body and their successors
struct Cfg {
    std::vector<std::size_t> start;           // first instruction of each block
    std::vector<std::size_t> end;             // one past the last
    std::vector<std::vector<std::size_t>> succ;
};

Cfg buildCfg(const std::vector<IRInstruction>& body) {
    Cfg g;
    const std::size_t n = body.size();
    std::vector<bool> leader(n + 1, false);
    if (n > 0) {
        leader[0] = true;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (body[i].opcode == "LABEL") {
            leader[i] = true;
        }
        if (endsBlock(body[i].opcode) && i + 1 < n) {
            leader[i + 1] = true;
        }
    }
    std::map<std::string, std::size_t> blockOfLabel;
    std::vector<std::size_t> blockOf(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (leader[i]) {
            if (!g.start.empty()) {
                g.end.push_back(i);
            }
            g.start.push_back(i);
        }
        blockOf[i] = g.start.size() - 1;
        if (body[i].opcode == "LABEL") {
            blockOfLabel[body[i].dest] = g.start.size() - 1;
        }
    }
    if (!g.start.empty()) {
        g.end.push_back(n);
    }
    g.succ.resize(g.start.size());
    for (std::size_t b = 0; b < g.start.size(); ++b) {
        const IRInstruction& last = body[g.end[b] - 1];
        const bool hasNext = b + 1 < g.start.size();
        if (isJump(last.opcode)) {
            const auto t = blockOfLabel.find(last.dest);
            if (t == blockOfLabel.end()) {
                invariant("jump to unknown label " + last.dest);
            }
            g.succ[b].push_back(t->second);
            if (last.opcode == "JMP_FALSE" && hasNext) {
                g.succ[b].push_back(b + 1);
            }
        } else if (last.opcode != "RET" && last.opcode != "RET_VOID" && hasNext) {
            g.succ[b].push_back(b + 1);
        }
    }
    return g;
}

// Forward data-flow (constant propagation) to a fixpoint. The entry state knows no
// constant: parameters and not-yet-written locals are unknown. An unreached block
// has no state.
std::vector<std::pair<bool, State>> solve(const std::vector<IRInstruction>& body, const Cfg& g) {
    std::vector<std::pair<bool, State>> in(g.start.size(), std::make_pair(false, State()));
    if (g.start.empty()) {
        return in;
    }
    in[0].first = true;
    std::vector<std::size_t> work = {0};
    std::size_t guard = 0;
    while (!work.empty()) {
        if (++guard > 1000000) {
            invariant("constant propagation did not converge");
        }
        const std::size_t b = work.back();
        work.pop_back();
        State s = in[b].second;
        for (std::size_t i = g.start[b]; i < g.end[b]; ++i) {
            transfer(s, body[i]);
        }
        for (std::size_t t : g.succ[b]) {
            State next = in[t].first ? meet(in[t].second, s) : s;
            if (!in[t].first || next != in[t].second) {
                in[t] = std::make_pair(true, next);
                work.push_back(t);
            }
        }
    }
    return in;
}

// The operand slots that are read as values (Section 5.5 opcode table)
std::vector<std::string*> valueSlots(IRInstruction& in) {
    const std::string& op = in.opcode;
    if (isArith(op) || isCmp(op) || op == "DIV") return {&in.arg1, &in.arg2};
    if (op == "ASSIGN" || op == "JMP_FALSE" || op == "PARAM" || op == "RET") return {&in.arg1};
    if (op == "FIELD_STORE") return {&in.arg2};
    return {};
}

} // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

bool Optimizer1::optimize(const std::string& inputIrPath, const std::string& inputSymPath) {
    reset();
    SymReader symReader;
    if (!symReader.read(inputSymPath)) {
        return fail(symReader.getErrorCode(), symReader.getErrorMessage(), false);
    }
    table_ = symReader.getSymbolTable();
    totalAstNodes_ = static_cast<int>(table_.nodeTypes.size());   // == @TOTAL_NODES (Section 5.4 Rule 5)
    ir_schema::Context ctx;
    ctx.symbols = &table_;
    ctx.totalAstNodes = totalAstNodes_;
    IrReader irReader;
    if (!irReader.read(inputIrPath, ctx)) {
        return fail(irReader.getErrorCode(), irReader.getErrorMessage(), false);
    }
    sourceFilename_ = irReader.getSourceFilename();
    if (symReader.getSourceFilename() != sourceFilename_) {
        return fail("FATAL_IO_INVARIANT_VIOLATION", ".sym @SOURCE '" + symReader.getSourceFilename() +
                                                    "' does not match .ir @SOURCE '" + sourceFilename_ + "'");
    }
    try {
        const std::vector<IRInstruction>& in = irReader.getInstructions();
        std::size_t i = 0;
        while (i < in.size()) {
            if (in[i].opcode != "FUNC_BEGIN") {
                invariant("instruction " + std::to_string(i) + " lies outside a function");
            }
            std::size_t e = i + 1;
            while (e < in.size() && in[e].opcode != "FUNC_END") {
                ++e;
            }
            std::vector<IRInstruction> body(in.begin() + static_cast<long>(i) + 1, in.begin() + static_cast<long>(e));
            int rounds = 0;
            while (optimizeFunction(body)) {
                if (++rounds > 1000) {
                    invariant("optimization did not reach a fixpoint");
                }
            }
            stats_.iterations += rounds + 1;
            ir_.push_back(in[i]);
            ir_.insert(ir_.end(), body.begin(), body.end());
            ir_.push_back(in[e]);
            i = e + 1;
        }
        for (std::size_t k = 0; k < ir_.size(); ++k) {
            ir_[k].irId = static_cast<int>(k);
        }
        ir_schema::Violation v;
        if (!ir_schema::validateProgram(ir_, "ICC_OPT1_IR", ctx, v)) {
            invariant("internal error: optimized IR violates the .ir schema at instruction " + std::to_string(v.index) +
                      ": " + v.message);
        }
    } catch (const OptError& e) {
        return fail(e.code, e.detail);
    } catch (const std::exception& ex) {
        return fail("", std::string("Unexpected runtime exception during Optimizer 1: ") + ex.what());
    }
    optimized_ = true;
    return true;
}

bool Optimizer1::writeOpt1(const std::string& outputPath) {
    if (!optimized_) {
        hasError_ = true;
        errorCode_.clear();
        errorMessage_ = "writeOpt1() requires a preceding successful optimize()";
        return false;
    }
    ir_schema::Context ctx;
    ctx.symbols = &table_;
    ctx.totalAstNodes = totalAstNodes_;
    IrWriter writer;
    if (!writer.write(outputPath, "ICC_OPT1_IR", sourceFilename_, ir_, ctx)) {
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

const std::vector<IRInstruction>& Optimizer1::getInstructions() const { return ir_; }
const std::string& Optimizer1::getSourceFilename() const { return sourceFilename_; }
const Optimizer1::Stats& Optimizer1::getStats() const { return stats_; }
bool Optimizer1::hasError() const { return hasError_; }
const std::string& Optimizer1::getErrorCode() const { return errorCode_; }
const std::string& Optimizer1::getErrorMessage() const { return errorMessage_; }

void Optimizer1::reset() {
    ir_.clear();
    table_ = SymbolTable();
    sourceFilename_.clear();
    totalAstNodes_ = -1;
    stats_ = Stats();
    optimized_ = false;
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
}

bool Optimizer1::fail(const std::string& code, const std::string& detail, bool decorate) {
    const std::string source = sourceFilename_;
    reset();
    hasError_ = true;
    errorCode_ = code;
    std::ostringstream oss;
    if (decorate && !code.empty()) {
        oss << code;
        if (!source.empty()) {
            oss << " in " << source;
        }
        oss << ": ";
    }
    oss << detail;
    errorMessage_ = oss.str();
    return false;
}

// ---------------------------------------------------------------------------
// The passes (one round; the caller repeats until nothing changes)
// ---------------------------------------------------------------------------

bool Optimizer1::optimizeFunction(std::vector<IRInstruction>& body) {
    bool changed = false;
    changed = propagateAndFold(body) || changed;
    changed = foldBranches(body) || changed;
    changed = removeUnreachable(body) || changed;
    changed = removeJumpsToNext(body) || changed;
    changed = removeUnusedLabels(body) || changed;
    changed = removeDead(body) || changed;
    return changed;
}

// Constant propagation over the CFG, then: every value operand that is a known
// constant at its program point becomes lit:<value>, and the algebraic identities
// x + 0, 0 + x, x - 0, x * 1, 1 * x, x / 1 become ASSIGN dest, x. Instructions whose
// result is a constant (folded ADD/SUB/MUL/CMP, x * 0) are left in place: once all
// their uses read the literal they are dead temporaries and removeDead drops them.
bool Optimizer1::propagateAndFold(std::vector<IRInstruction>& body) {
    const Cfg g = buildCfg(body);
    const std::vector<std::pair<bool, State>> in = solve(body, g);
    bool changed = false;
    for (std::size_t b = 0; b < g.start.size(); ++b) {
        if (!in[b].first) {
            continue;   // unreachable: removed by removeUnreachable
        }
        State s = in[b].second;
        for (std::size_t i = g.start[b]; i < g.end[b]; ++i) {
            IRInstruction& ins = body[i];
            for (std::string* slot : valueSlots(ins)) {
                long long v = 0;
                if (isVar(*slot) && known(s, *slot, v)) {
                    *slot = lit(v);
                    ++stats_.propagated;
                    changed = true;
                }
            }
            const std::string& op = ins.opcode;
            const std::string& t = ins.dataType;
            auto isLitValue = [&](const std::string& x, long long want) {
                return isLit(x) && normalizeValue(litValue(x), t) == want;
            };
            std::string keep;
            const bool bothLit = isLit(ins.arg1) && isLit(ins.arg2);
            if (!bothLit) {
                if ((op == "ADD" && isLitValue(ins.arg2, 0)) || (op == "SUB" && isLitValue(ins.arg2, 0)) ||
                    (op == "MUL" && isLitValue(ins.arg2, 1)) || (op == "DIV" && isLitValue(ins.arg2, 1))) {
                    keep = ins.arg1;
                } else if ((op == "ADD" && isLitValue(ins.arg1, 0)) || (op == "MUL" && isLitValue(ins.arg1, 1))) {
                    keep = ins.arg2;
                }
            }
            if (!keep.empty()) {
                ins.opcode = "ASSIGN";
                ins.arg1 = keep;
                ins.arg2 = "@NONE";
                ins.comment += " (identity)";
                ++stats_.identities;
                changed = true;
            }
            transfer(s, ins);
        }
    }
    return changed;
}

// JMP_FALSE on a literal: never taken (removed) or always taken (JMP)
bool Optimizer1::foldBranches(std::vector<IRInstruction>& body) {
    bool changed = false;
    for (std::size_t i = 0; i < body.size();) {
        IRInstruction& in = body[i];
        if (in.opcode == "JMP_FALSE" && isLit(in.arg1)) {
            ++stats_.branchesFolded;
            changed = true;
            if (normalizeValue(litValue(in.arg1), in.dataType) != 0) {
                body.erase(body.begin() + static_cast<long>(i));
                continue;
            }
            in.opcode = "JMP";
            in.dataType = "@NONE";
            in.arg1 = "@NONE";
            in.comment = "always jump to " + in.dest.substr(4) + " (the condition is constant false)";
        }
        ++i;
    }
    return changed;
}

// Blocks that no path from the function entry reaches. The function's final
// RET / RET_VOID is kept even then, because Section 5.5 Rule 5 requires it before
// FUNC_END (it can be unreachable only behind an infinite loop).
bool Optimizer1::removeUnreachable(std::vector<IRInstruction>& body) {
    const Cfg g = buildCfg(body);
    if (g.start.empty()) {
        return false;
    }
    std::vector<bool> reached(g.start.size(), false);
    std::vector<std::size_t> work = {0};
    reached[0] = true;
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        for (std::size_t t : g.succ[b]) {
            if (!reached[t]) {
                reached[t] = true;
                work.push_back(t);
            }
        }
    }
    std::vector<IRInstruction> out;
    bool changed = false;
    for (std::size_t b = 0; b < g.start.size(); ++b) {
        for (std::size_t i = g.start[b]; i < g.end[b]; ++i) {
            const bool finalReturn = (i + 1 == body.size()) &&
                                     (body[i].opcode == "RET" || body[i].opcode == "RET_VOID");
            if (reached[b] || finalReturn) {
                out.push_back(body[i]);
            } else {
                ++stats_.unreachableRemoved;
                changed = true;
            }
        }
    }
    body.swap(out);
    return changed;
}

// A JMP / JMP_FALSE whose target label follows it directly (possibly after other
// labels): both outcomes continue at the same instruction, and the condition
// operand (sym:, %t or lit:) has no side effect
bool Optimizer1::removeJumpsToNext(std::vector<IRInstruction>& body) {
    bool changed = false;
    for (std::size_t i = 0; i < body.size();) {
        if (isJump(body[i].opcode)) {
            bool toNext = false;
            for (std::size_t j = i + 1; j < body.size() && body[j].opcode == "LABEL"; ++j) {
                toNext = toNext || body[j].dest == body[i].dest;
            }
            if (toNext) {
                body.erase(body.begin() + static_cast<long>(i));
                ++stats_.jumpsRemoved;
                changed = true;
                continue;
            }
        }
        ++i;
    }
    return changed;
}

bool Optimizer1::removeUnusedLabels(std::vector<IRInstruction>& body) {
    std::set<std::string> targets;
    for (const IRInstruction& in : body) {
        if (isJump(in.opcode)) {
            targets.insert(in.dest);
        }
    }
    bool changed = false;
    for (std::size_t i = 0; i < body.size();) {
        if (body[i].opcode == "LABEL" && targets.count(body[i].dest) == 0) {
            body.erase(body.begin() + static_cast<long>(i));
            ++stats_.labelsRemoved;
            changed = true;
            continue;
        }
        ++i;
    }
    return changed;
}

// Dead temporaries: a pure value computation whose %t is never read.
// Dead stores: ASSIGN / FIELD_STORE to a local (LOCAL_VAR / STRUCT_VAR in .sym) that
// no instruction of the function reads. DIV, CALL, CALL_VOID, PARAM, RET and jumps
// are never removed here, whatever happens to their results.
bool Optimizer1::removeDead(std::vector<IRInstruction>& body) {
    bool changed = false;
    bool again = true;
    while (again) {
        again = false;
        std::set<std::string> reads;
        for (const IRInstruction& in : body) {
            for (const std::string* a : {&in.arg1, &in.arg2}) {
                if (isVar(*a)) {
                    reads.insert(*a);
                }
            }
        }
        for (std::size_t i = 0; i < body.size();) {
            const IRInstruction& in = body[i];
            bool dead = false;
            if (isPureValue(in.opcode) && isTemp(in.dest) && reads.count(in.dest) == 0) {
                dead = true;
                ++stats_.deadTemps;
            } else if ((in.opcode == "ASSIGN" || in.opcode == "FIELD_STORE") && isSym(in.dest) &&
                       reads.count(in.dest) == 0) {
                const std::size_t c = in.dest.find(':', 4);
                const std::size_t id = static_cast<std::size_t>(std::stoul(in.dest.substr(4, c - 4)));
                if (id >= table_.symbols.size()) {
                    invariant("symbol " + in.dest + " is not in .sym Section 4");
                }
                const std::string& kind = table_.symbols[id].symKind;
                if (kind == "LOCAL_VAR" || kind == "STRUCT_VAR") {
                    dead = true;
                    ++stats_.deadStores;
                }
            }
            if (dead) {
                body.erase(body.begin() + static_cast<long>(i));
                changed = true;
                again = true;
                continue;
            }
            ++i;
        }
    }
    return changed;
}
