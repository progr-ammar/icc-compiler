#ifndef ICC_IR_H
#define ICC_IR_H

#include <string>

// Section 4.1 (Specification v1.4), structure 6: Target-Neutral IR Instruction
// (Decision C1 locked to Option A: .ir / .opt1.ir).
// Created in RAM by the Phase 4 IR Builder (or Phase 6 Optimizer 1) -> serialized by IrWriter
// -> deserialized into independent RAM by IrReader (Phase 4 CodeGen 1, Phase 6 Optimizer 1).
struct IRInstruction {
    int irId = 0;            // Sequential instruction index (0 .. IrCount-1)
    std::string opcode;      // One of the 23 defined IR opcodes (Section 5.5)
    std::string dataType;    // Operand/operation primitive type ("int16", "int32", "uint16", "uint32", "char", "BOOL_COND", "khali", "@NONE")
    std::string dest;        // Destination ("sym:2:area", "%t0", "lbl:L_END_1", "fn:calcArea", "field:..." never; or "@NONE")
    std::string arg1;        // First operand ("sym:0:w", "lit:10", "%t3", "fn:calcArea", "field:0:Box:0:width", or "@NONE")
    std::string arg2;        // Second operand ("sym:1:h", "field:0:Box:0:width", "argc:2", or "@NONE")
    int astNodeId = -1;      // Originating ASTNode.nodeId (-1 if synthetic)
    std::string comment;     // Human-readable trace comment
};

#endif // ICC_IR_H
