#ifndef ICC_ASM_WRITER_H
#define ICC_ASM_WRITER_H

#include <cstddef>
#include <string>

#include "asm.h"
#include "asm_schema.h"

// Structured-Assembly Serializer (Specification v1.4, Sections 4.1, 5.1, 5.6-B & 5.7)
// Responsibility: validates an AsmModule against the shared asm_schema rules and
// serializes it in binary LF mode:
//   ; @FORMAT | <TAG> | v1.0
//   ; @SOURCE | <source>
//   ; @TOTAL_RECORDS | <M>
//   ; @MEM_STRUCT ... / ; @MEM_FUNC ... / ; @MEM_SYM ... / ; @MEM_TEMP ...
//   <nasm text padded to column 31>; @DIR|@LBL|@INS | ...
//   ; @END_FILE
// Shared by CodeGen 1 (Phase 4) and later by Phases 5, 7 and 8. No file is
// created when validation fails.
class AsmWriter {
public:
    AsmWriter() = default;

    bool write(const std::string& outputAsmPath,
               const AsmModule& module,
               const asm_schema::Context& context = asm_schema::Context());

    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

    // NASM text is padded with spaces to this column before "; @" (Section 5.6-F layout)
    static constexpr std::size_t kCommentColumn = 31;

private:
    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    bool recordError(const std::string& code, const std::string& message);
};

#endif // ICC_ASM_WRITER_H
