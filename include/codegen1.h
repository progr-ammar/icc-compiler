#ifndef ICC_CODEGEN1_H
#define ICC_CODEGEN1_H

#include <map>
#include <string>
#include <vector>

#include "asm.h"
#include "ir.h"
#include "sym.h"

// Phase 4 CodeGen 1 (Specification v1.4, Sections 4.1, 5.6-A/B/D/F; Decision C1 = Option A)
//
// File-decoupled pipeline:
//   <prog>.ir  --IrReader-->  (target-neutral IR, validated against the .sym)
//   <prog>.sym --SymReader--> (structs, signatures, symbols; NODE_TYPES gives the
//                              .ast node count by Section 5.4 Rule 5)
//   -> Phase 4 layout: 4-byte field slots, parameters at [ebp + 8 + 4i], locals in
//      SYM_ID order then IR temporaries in %t order below ebp, STACK_FRAME_BYTES
//   -> one fixed 32-bit x86 NASM template per IR instruction (Section 5.6-D)
//   -> AsmWriter --> <prog>.cg1.asm (tag ICC_CG1_ASM)
//
// No in-memory IR or SymbolTable is ever accepted from another phase.
class CodeGen1 {
public:
    CodeGen1() = default;

    // Reads inputIrPath (ICC_IR, or ICC_OPT1_IR once Phase 6 exists) and the
    // module's inputSymPath and generates the .cg1.asm module in memory. Clears
    // all previous state at entry; on failure the module is cleared and the
    // diagnostic (a propagated FATAL_IO_* / OS error, or
    // FATAL_IO_INVARIANT_VIOLATION) is recorded.
    bool generate(const std::string& inputIrPath, const std::string& inputSymPath);

    // Serializes the module of the last successful generate() through AsmWriter,
    // with every AST_NODE_ID checked against the module's .ast node count.
    bool writeAsm(const std::string& outputAsmPath);

    const AsmModule& getModule() const;
    // The .sym table with the Phase 4 layout fields filled in (byteSize,
    // slotOffset, totalSlotBytes, stackFrameBytes, ebpOffset); never serialized
    // to .sym (Section 4.1): it is carried by the ; @MEM_* header lines.
    const SymbolTable& getLayout() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

private:
    struct Operand {
        std::string kind;   // "sym", "temp", "lit", "field", "fn", "lbl", "argc", "none"
        long long num = -1; // symId, temp number, literal value, struct id, argc
        long long num2 = -1;// field index
        std::string name;   // identName, function or label name, temp name
    };

    SymbolTable table_;
    std::vector<IRInstruction> ir_;
    std::string sourceFilename_;
    int totalAstNodes_ = -1;
    AsmModule module_;
    bool generated_ = false;

    // Per-function temporary slots: function -> temp number -> EBP offset
    std::map<std::string, std::map<long long, int>> tempOffset_;
    std::string curFunc_;
    std::string curRetType_;

    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    void reset();
    bool fail(const std::string& code, const std::string& detail, bool decorate = true);

    void computeLayout();
    static Operand parse(const std::string& text);
    const SymbolTableEntry& symbol(const Operand& o) const;
    std::string displayName(const Operand& o) const;
    std::string symAddress(const Operand& o) const;
    std::string tempAddress(const Operand& o) const;
    std::string fieldAddress(const Operand& var, const Operand& field, std::string& fieldTypeOut,
                             std::string& fieldTextOut) const;

    void emitDir(const std::string& kind, const std::string& sym, const std::string& comment);
    void emitLabel(const std::string& name, const std::string& kind, int node, const std::string& comment);
    void emitIns(const std::string& op, const std::string& op1, const std::string& op2, const std::string& dt, int node,
                 const std::string& comment);

    void load(const std::string& reg, const Operand& o, const std::string& dt, int node, const std::string& comment);
    void store(const Operand& dest, const std::string& dt, int node, const std::string& comment);
    void epilogue(const std::string& retType, int node);

    void lowerFunctionBegin(std::size_t index);
    void lowerInstruction(std::size_t index);
    void lowerCall(std::size_t index);
};

#endif // ICC_CODEGEN1_H
