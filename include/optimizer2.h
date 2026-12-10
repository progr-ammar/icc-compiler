#ifndef ICC_OPTIMIZER2_H
#define ICC_OPTIMIZER2_H

#include <string>
#include <vector>

#include "asm.h"

// Phase 7 Optimizer 2 (Specification v1.4, Section 5.6-E and its Phase 7 resolutions)
//
// File-decoupled pipeline:
//   <prog>.cg2.asm --AsmReader--> (records + memory map)
//   -> per function, with a backward liveness analysis of ecx, edx and EFLAGS over
//      the function's records (labels, je / jmp, loop back-edges; call clobbers
//      eax / ecx / edx / EFLAGS; only eax is live at ret):
//        1-2. multiplication by 2^k  -> shl  (int32/uint32 on eax, int16/uint16 on ax)
//        3.   unsigned division by 2^k -> shr (uint32 on eax, uint16 on ax)
//        4.   32-bit store / reload forwarding
//        5.   mov reg, 0 -> xor reg, reg where EFLAGS are dead
//        6.   conservative 32-bit loop-counter promotion to ebx
//   -> AsmWriter --> <prog>.opt2.asm (tag ICC_OPT2_ASM)
//
// .cg2.asm is the only input; no in-memory object is accepted from another phase.
class Optimizer2 {
public:
    struct Stats {
        int mulShifts = 0;    // imul by 2^k -> shl
        int divShifts = 0;    // div by 2^k -> shr
        int forwarded = 0;    // 32-bit reloads deleted
        int xorZeroed = 0;    // mov reg, 0 -> xor reg, reg
        int promoted = 0;     // functions whose loop counter now lives in ebx
        std::vector<std::string> promotedNames;   // "function:local"
    };

    Optimizer2() = default;

    // Reads inputPath (ICC_CG2_ASM, or ICC_OPT2_ASM to re-optimize) and optimizes in
    // memory. Clears all previous state at entry; on failure the module is cleared
    // and the diagnostic recorded.
    bool optimize(const std::string& inputPath);

    // Writes the last successful result through AsmWriter as ICC_OPT2_ASM.
    bool writeAsm(const std::string& outputPath);

    const AsmModule& getModule() const;
    const Stats& getStats() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

private:
    AsmModule module_;
    Stats stats_;
    bool optimized_ = false;

    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    void reset();
    bool fail(const std::string& code, const std::string& detail, bool decorate = true);

    bool shiftPass(std::vector<AsmRecord>& body);
    bool forwardPass(std::vector<AsmRecord>& body, const std::string& func);
    bool xorPass(std::vector<AsmRecord>& body);
    void promotePass(std::vector<AsmRecord>& body, const std::string& func);
};

#endif // ICC_OPTIMIZER2_H
