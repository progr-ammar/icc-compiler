#ifndef ICC_ASM_READER_H
#define ICC_ASM_READER_H

#include <string>

#include "asm.h"
#include "asm_schema.h"

// Structured-Assembly Deserializer (Specification v1.4, Sections 4.1, 5.1, 5.6-B/C & 5.7)
// Responsibility: reads any assembly stage file (.cg1.asm, .cg2.asm, .opt1.asm,
// .opt2.asm, .linked.asm), enforces the header/footer contract, @TOTAL_RECORDS
// accounting, record shapes, field classes and escaping, and the complete
// AsmReader validation protocol (Section 5.6-C), and reconstructs an independent
// AsmModule. Shared by Phases 4, 5, 7 and 8.
class AsmReader {
public:
    AsmReader() = default;

    // Reads and validates inputAsmPath. Clears previous state at entry.
    // context.totalAstNodes >= 0 also checks every AST_NODE_ID against the
    // module's .ast (not for ICC_LINKED_ASM). Returns true iff every check passes;
    // on failure all data is cleared.
    bool read(const std::string& inputAsmPath, const asm_schema::Context& context = asm_schema::Context());

    const AsmModule& getModule() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;
    int getErrorLine() const;

private:
    AsmModule module_;

    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;
    int errorLine_ = 0;

    bool fail(const std::string& code, int fileLine, const std::string& detail);
};

#endif // ICC_ASM_READER_H
