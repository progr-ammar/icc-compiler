#ifndef ICC_IR_WRITER_H
#define ICC_IR_WRITER_H

#include <string>
#include <vector>

#include "ir.h"
#include "ir_schema.h"

// Phase 4 IR Serializer (Specification v1.4, Sections 4.1, 5.1 & 5.5; Decision C1 = Option A)
// Responsibility: Validates one module's instruction list against the shared
// ir_schema rules and serializes it as an ICC_IR or ICC_OPT1_IR v1.0 file in
// binary LF mode. No file is created when validation fails.
class IrWriter {
public:
    IrWriter() = default;

    // formatTag: "ICC_IR" (.ir) or "ICC_OPT1_IR" (.opt1.ir).
    // context: optional .sym / .ast cross-check data (see ir_schema::Context).
    bool write(const std::string& outputIrPath,
               const std::string& formatTag,
               const std::string& sourceFilename,
               const std::vector<IRInstruction>& instructions,
               const ir_schema::Context& context = ir_schema::Context());

    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;

private:
    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;

    bool recordError(const std::string& code, const std::string& message);
};

#endif // ICC_IR_WRITER_H
