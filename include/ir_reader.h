#ifndef ICC_IR_READER_H
#define ICC_IR_READER_H

#include <string>
#include <vector>

#include "ir.h"
#include "ir_schema.h"

// Phase 4/6 IR Deserializer (Specification v1.4, Sections 4.1, 5.1 & 5.5; Decision C1 = Option A)
// Responsibility: Reads an ICC_IR or ICC_OPT1_IR v1.0 file, enforces the
// header/footer contract, record count, field syntax and escaping, the 23-opcode
// table and the six IR validation rules, and reconstructs an independent
// std::vector<IRInstruction>.
class IrReader {
public:
    IrReader() = default;

    // Reads and validates inputIrPath. Clears previous state at entry.
    // context: optional .sym (Rules 4 and 6) and @TOTAL_NODES of the .ast (Rule 6)
    // that the caller has read from disk with SymReader / AstReader.
    // Returns true iff every check passes; on failure all data is cleared.
    bool read(const std::string& inputIrPath, const ir_schema::Context& context = ir_schema::Context());

    const std::vector<IRInstruction>& getInstructions() const;
    const std::string& getFormatTag() const;          // "ICC_IR" or "ICC_OPT1_IR"
    const std::string& getSourceFilename() const;
    bool hasError() const;
    const std::string& getErrorCode() const;
    const std::string& getErrorMessage() const;
    int getErrorLine() const;

private:
    std::vector<IRInstruction> instructions_;
    std::string formatTag_;
    std::string sourceFilename_;

    bool hasError_ = false;
    std::string errorCode_;
    std::string errorMessage_;
    int errorLine_ = 0;

    bool fail(const std::string& code, int fileLine, const std::string& detail);
};

#endif // ICC_IR_READER_H
