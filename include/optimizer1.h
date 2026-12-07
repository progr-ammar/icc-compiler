#ifndef ICC_OPTIMIZER1_H
#define ICC_OPTIMIZER1_H

#include <set>
#include <string>
#include <vector>

#include "ir.h"
#include "sym.h"

// Phase 6 Optimizer 1 (Specification v1.4, Sections 3.4 rule 3 and 5.5; Decision C1 = Option A)
//
// File-decoupled pipeline:
//   <prog>.ir  --IrReader--> (target-neutral IR, validated against the .sym)
//   <prog>.sym --SymReader--> (symbol kinds and the .ast node count)
//   -> the Section 5.5 transformations, repeated until nothing changes:
//        constant propagation (forward data-flow over each function's CFG) and
//        width/sign-exact folding of ADD / SUB / MUL / CMP_*; algebraic identities;
//        folding JMP_FALSE on a constant; unreachable-code elimination; removal of
//        jumps to the next instruction and of unreferenced labels; dead-temporary
//        and dead-store elimination of pure instructions
//   -> IrWriter --> <prog>.opt1.ir (tag ICC_OPT1_IR)
//
// The IR is target-neutral: nothing here knows about registers, instructions,
// calling conventions or stack offsets. No in-memory IR or SymbolTable is ever
// accepted from another phase.
class Optimizer1 {
public:
    struct Stats {
        int iterations = 0;          // rounds of all passes until no change
        int propagated = 0;          // operands replaced by a constant
        int identities = 0;          // x + 0, x - 0, x * 1, x / 1 rewritten to ASSIGN
        int branchesFolded = 0;      // JMP_FALSE on a constant (removed or made JMP)
        int unreachableRemoved = 0;  // instructions in blocks no path reaches
        int jumpsRemoved = 0;        // JMP / JMP_FALSE to the instruction that follows anyway
        int labelsRemoved = 0;       // labels no jump refers to
        int deadTemps = 0;           // pure instructions whose temporary is never used
        int deadStores = 0;          // ASSIGN / FIELD_STORE to a never-read local
    };

    Optimizer1() = default;

    // Reads inputIrPath (ICC_IR, or ICC_OPT1_IR to re-optimize) and the module's
    // inputSymPath and optimizes in memory. Clears all previous state at entry; on
    // failure the result is cleared and the diagnostic recorded.
    bool optimize(const std::string& inputIrPath, const std::string& inputSymPath);

    // Writes the last successful result through IrWriter as ICC_OPT1_IR.
    bool writeOpt1(const std::string& outputPath);

    const std::vector<IRInstruction>& getInstructions() const;
    const std::string& getSourceFilename() const;
    const Stats& getStats() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

private:
    std::vector<IRInstruction> ir_;
    SymbolTable table_;
    std::string sourceFilename_;
    int totalAstNodes_ = -1;
    Stats stats_;
    bool optimized_ = false;

    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    void reset();
    bool fail(const std::string& code, const std::string& detail, bool decorate = true);

    // One function's body: instructions strictly between FUNC_BEGIN and FUNC_END
    bool optimizeFunction(std::vector<IRInstruction>& body);
    bool propagateAndFold(std::vector<IRInstruction>& body);
    bool foldBranches(std::vector<IRInstruction>& body);
    bool removeUnreachable(std::vector<IRInstruction>& body);
    bool removeJumpsToNext(std::vector<IRInstruction>& body);
    bool removeUnusedLabels(std::vector<IRInstruction>& body);
    bool removeDead(std::vector<IRInstruction>& body);
};

#endif // ICC_OPTIMIZER1_H
