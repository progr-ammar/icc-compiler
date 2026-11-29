#ifndef ICC_IR_SCHEMA_H
#define ICC_IR_SCHEMA_H

#include <string>
#include <vector>

#include "ir.h"
#include "sym.h"

// Shared .ir / .opt1.ir rules (Specification v1.4, Section 5.5: 23-opcode table,
// operand conventions and the six IR Structural & IrReader Validation Rules).
// Used by IrWriter (before serializing) and IrReader (after deserializing).
namespace ir_schema {

// "ICC_IR" (.ir, IR Builder) or "ICC_OPT1_IR" (.opt1.ir, Optimizer 1)
bool isValidTag(const std::string& tag);

// Optional cross-file context. Rules 4 (callee signature) and 6 (sym:/field:
// operands, AST_NODE_ID range) need the module's .sym and .ast; the caller reads
// them from disk with SymReader / AstReader and passes the results here.
struct Context {
    const SymbolTable* symbols = nullptr;   // nullptr: skip .sym cross-checks
    int totalAstNodes = -1;                 // < 0: only AST_NODE_ID >= -1 is checked
};

// Location of a failure: index of the offending instruction (-1: whole file).
struct Violation {
    int index = -1;
    std::string message;
};

// Validates one module's complete instruction list against the opcode table
// and Rules 1-6. For tag ICC_OPT1_IR the temporaries need not be numbered
// without gaps (Optimizer 1 may delete temporaries, never redefine one).
bool validateProgram(const std::vector<IRInstruction>& program,
                     const std::string& tag,
                     const Context& context,
                     Violation& out);

} // namespace ir_schema

#endif // ICC_IR_SCHEMA_H
