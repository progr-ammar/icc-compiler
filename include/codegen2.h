#ifndef ICC_CODEGEN2_H
#define ICC_CODEGEN2_H

#include <string>

#include "asm.h"

// Phase 5 CodeGen 2 (Specification v1.4, Section 5.6-E and its Phase 5 resolution)
//
// File-decoupled pipeline:
//   <prog>.cg1.asm --AsmReader--> (records + memory map)
//   -> remove the temporary-slot round trips that provably preserve semantics:
//        eax consumer: `mov dword [t], eax` + `mov eax, dword [t]` (adjacent) -> deleted
//        ecx consumer: `mov dword [t], eax`, <load other operand into eax>,
//                      `mov ecx, dword [t]`                  -> `mov ecx, eax`, <load>
//      every other temporary keeps its slot and its ; @MEM_TEMP line
//   -> compact the surviving temporary slots directly below the locals, rewrite
//      their [ebp - k] operands, ; @MEM_FUNC and the prologue `sub esp, N`
//   -> AsmWriter --> <prog>.cg2.asm (tag ICC_CG2_ASM)
//
// .cg1.asm is the only input (Section 1.4): no in-memory CodeGen 1 or SymbolTable
// object is ever accepted from another phase.
class CodeGen2 {
public:
    struct Stats {
        int eliminatedEax = 0;   // round trips removed with the value kept in eax
        int eliminatedEcx = 0;   // round trips replaced by `mov ecx, eax`
        int retained = 0;        // temporaries that keep their stack slot
    };

    CodeGen2() = default;

    // Reads and validates inputCg1Path (ICC_CG1_ASM) and builds the .cg2.asm module
    // in memory. Clears all previous state at entry; on failure the module is
    // cleared and the diagnostic (a propagated FATAL_IO_* / OS error, or
    // FATAL_IO_INVARIANT_VIOLATION) is recorded.
    bool generate(const std::string& inputCg1Path);

    // Serializes the module of the last successful generate() through AsmWriter.
    bool writeAsm(const std::string& outputAsmPath);

    const AsmModule& getModule() const;
    const Stats& getStats() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

private:
    AsmModule module_;
    Stats stats_;
    bool generated_ = false;

    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    void reset();
    bool fail(const std::string& code, const std::string& detail, bool decorate = true);
    void transform(const AsmModule& cg1);
};

#endif // ICC_CODEGEN2_H
