#ifndef ICC_IR_BUILDER_H
#define ICC_IR_BUILDER_H

#include <set>
#include <string>
#include <vector>

#include "ast.h"
#include "ir.h"
#include "sym.h"

// Phase 4 IR Builder (Specification v1.4, Section 5.5; Decision C1 = Option A)
//
// File-decoupled pipeline:
//   <prog>.ast --AstReader--> (tree)
//   <prog>.sym --SymReader--> (symbols, signatures, @NODE_TYPE annotations;
//                              NODE_TYPES == @TOTAL_NODES is enforced)
//   -> lowering to target-neutral three-address IR (Section 5.5 conventions)
//   -> self-check against ir_schema (Rules 1-6 + operand typing)
//   -> IrWriter --> <prog>.ir (tag ICC_IR)
//
// No in-memory AST or SymbolTable is ever accepted from another phase.
class IrBuilder {
public:
    IrBuilder() = default;

    // Reads inputAstPath and inputSymPath (the .sym Phase 3 wrote for that .ast)
    // and lowers every function defined in the .ast. Clears all previous state at
    // entry. On failure the instruction list is cleared and the diagnostic (a
    // propagated FATAL_IO_* / OS error, or FATAL_IO_INVARIANT_VIOLATION when the
    // two files do not describe the same analyzed module) is recorded.
    bool build(const std::string& inputAstPath, const std::string& inputSymPath);

    // Serializes the IR of the last successful build() through IrWriter as an
    // ICC_IR v1.0 file, validated against the same .sym and .ast node count.
    bool writeIr(const std::string& outputIrPath);

    const std::vector<IRInstruction>& getInstructions() const;
    const std::string& getSourceFilename() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

private:
    // Inputs (reconstructed from disk)
    std::vector<ASTNode> nodes_;
    SymbolTable table_;
    std::string sourceFilename_;
    bool built_ = false;

    // Output
    std::vector<IRInstruction> instrs_;

    // Lowering state
    int labelCounter_ = 0;           // per file, shared by agar and jabtak (Section 5.5)
    int tempCounter_ = 0;            // per function, restarts at %t0
    std::string curFuncName_;
    std::string curRetType_;
    std::set<int> readSymbols_;      // symIds read anywhere in the current function

    // Diagnostics
    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    void reset();
    bool fail(const std::string& code, const std::string& detail, bool decorate = true);

    const ASTNode& node(int id) const;
    const NodeTypeAnnotation& ann(int id) const;
    const ASTNode& child(int id, std::size_t index) const;
    const FunctionInfo& functionNamed(const std::string& name, int atNode) const;
    const SymbolTableEntry& symbolOf(int varRefNode) const;
    std::string fieldOperand(int fieldAccessNode, std::string& baseSymOut, std::string& fieldTypeOut) const;

    void emit(const std::string& opcode, const std::string& dataType, const std::string& dest,
              const std::string& arg1, const std::string& arg2, int astNodeId, const std::string& comment);
    std::string newTemp();
    std::string newLabelSuffix();

    void collectReads(int nodeId);
    void lowerFunction(int funcDefNode);
    void lowerBlock(int blockNode);
    void lowerStatement(int stmtNode);
    void lowerAssign(int assignNode);
    void lowerIf(int ifNode);
    void lowerWhile(int whileNode);
    void lowerReturn(int returnNode);
    std::string lowerCall(int callNode, bool asStatement);
    std::string lowerCondition(int condNode, std::string& dataTypeOut);
    std::string lowerExpr(int exprNode);

    std::string render(int exprNode) const;
};

#endif // ICC_IR_BUILDER_H
