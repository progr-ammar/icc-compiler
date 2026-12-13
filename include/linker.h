#ifndef ICC_LINKER_H
#define ICC_LINKER_H

#include <string>
#include <vector>

#include "asm.h"

// Phase 8 Linker (Specification v1.4, Section 5.7-B and its Phase 8 resolutions)
//
// File-decoupled pipeline, for K modules in command-line order:
//   <prog_m>.sym      --SymReader-->  cross-file checks of Section 5.7-B rule 1
//                                     (LINKER_ERROR_MISSING_MAIN, _MULTIPLE_MAIN,
//                                     _DUPLICATE_DEFINITION, _UNRESOLVED_EXTERNAL,
//                                     _SIGNATURE_MISMATCH)
//   <prog_m>.opt2.asm --AsmReader-->  merge: one section / extern / global header,
//                                     memory maps consolidated, module code verbatim
//                                     with branch labels prefixed M<m>_, then _start
//   -> AsmWriter --> <out>.linked.asm (tag ICC_LINKED_ASM)
//
// The Linker never changes an instruction of a module (no optimization).
class Linker {
public:
    struct Unit {
        std::string opt2Path;   // <prog>.opt2.asm
        std::string symPath;    // <prog>.sym
    };

    Linker() = default;

    // Reads, checks and merges `units` in memory. Clears all previous state at entry;
    // on failure the module is cleared and the diagnostic recorded.
    bool link(const std::vector<Unit>& units);

    // Writes the last successful result through AsmWriter as ICC_LINKED_ASM.
    bool writeLinked(const std::string& outputPath);

    const AsmModule& getModule() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

private:
    AsmModule module_;
    bool linked_ = false;

    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    void reset();
    bool fail(const std::string& code, const std::string& detail, bool decorate = true);
};

#endif // ICC_LINKER_H
