#ifndef ICC_ASM_H
#define ICC_ASM_H

#include <string>
#include <vector>

// Section 4.1 (Specification v1.4), structures 7 and 8: target-specific 32-bit x86
// NASM records and the memory-map metadata carried in assembly headers.
// Shared by every assembly stage file: .cg1.asm, .cg2.asm, .opt1.asm, .opt2.asm
// and .linked.asm (Sections 5.6 and 5.7).

// 7. Target-Specific 32-Bit x86 NASM Record
struct AsmRecord {
    int recId = 0;           // Sequential record index (0 .. TotalRecords-1)
    std::string recKind;     // "DIR" (directive), "LBL" (standalone label), or "INS" (instruction)
    std::string nasmText;    // Exact NASM text before '; @...'
    std::string field1;      // DIR: dirKind ("SECTION","GLOBAL","EXTERN") | LBL: labelName | INS: opcode
    std::string field2;      // DIR: symName | LBL: labelKind ("FUNC_ENTRY","BRANCH_TARGET") | INS: op1
    std::string field3;      // DIR: "@NONE" | LBL: enclosingFunc | INS: op2
    std::string dataType;    // INS: operand type ("int16", "int32", "uint16", "uint32", "char", "khali", "@NONE")
    int astNodeId = -1;      // Originating ASTNode.nodeId (-1 if synthetic)
    std::string comment;     // Human-readable comment
};

// 8. Memory-Map Metadata carried in assembly headers (Section 5.6-B)
struct MemStructInfo { std::string structName; int totalSlotBytes = 0; std::string fieldLayout; };      // ; @MEM_STRUCT
struct MemFuncInfo   { std::string funcName;   int stackFrameBytes = 0; };                              // ; @MEM_FUNC
struct MemSymInfo    { int symId = 0; std::string identName, enclosingFunc; int archByteSize = 0, ebpOffset = 0; };  // ; @MEM_SYM
struct MemTempInfo   { std::string tempName, enclosingFunc; int archByteSize = 0, ebpOffset = 0; };         // ; @MEM_TEMP

struct AsmModule {
    std::string format, source;                  // ; @FORMAT tag, ; @SOURCE
    std::vector<MemStructInfo> memStructs;
    std::vector<MemFuncInfo>   memFuncs;
    std::vector<MemSymInfo>    memSyms;
    std::vector<MemTempInfo>   memTemps;
    std::vector<AsmRecord>     records;
};

#endif // ICC_ASM_H
