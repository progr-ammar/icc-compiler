#include "ir_writer.h"

#include <cerrno>
#include <cstring>
#include <exception>
#include <fstream>
#include <sstream>

namespace {

// Single-pass Class A percent-escaping (Specification v1.4, Section 5.1 Rule 3)
std::string escapeClassA(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        switch (c) {
            case '%':  out.append("%25"); break;
            case '|':  out.append("%7C"); break;
            case '\n': out.append("%0A"); break;
            case '\r': out.append("%0D"); break;
            default:   out.push_back(c);  break;
        }
    }
    return out;
}

// Empty Class A text is written as the @NONE sentinel (Section 5.1 Rule 4)
std::string serializeClassA(const std::string& raw) {
    return raw.empty() ? "@NONE" : escapeClassA(raw);
}

std::string formatOsError(const std::string& action, const std::string& path, int errNum) {
    std::ostringstream oss;
    oss << "OS I/O error: failed to " << action << " '" << path << "'";
    if (errNum != 0) {
        oss << " (" << std::strerror(errNum) << ")";
    }
    return oss.str();
}

} // namespace

bool IrWriter::hasError() const {
    return hasError_;
}

const std::string& IrWriter::getErrorCode() const {
    return errorCode_;
}

const std::string& IrWriter::getErrorMessage() const {
    return errorMessage_;
}

bool IrWriter::recordError(const std::string& code, const std::string& message) {
    hasError_ = true;
    errorCode_ = code;
    errorMessage_ = message;
    return false;
}

bool IrWriter::write(const std::string& outputIrPath,
                     const std::string& formatTag,
                     const std::string& sourceFilename,
                     const std::vector<IRInstruction>& instructions,
                     const ir_schema::Context& context) {
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();

    try {
        if (sourceFilename == "@NONE") {
            return recordError("FATAL_IO_INVARIANT_VIOLATION",
                               "Source filename literal '@NONE' collides with the v1.4 missing-value sentinel");
        }
        for (const IRInstruction& in : instructions) {
            if (in.comment == "@NONE") {
                return recordError("FATAL_IO_INVARIANT_VIOLATION",
                                   "IR instruction " + std::to_string(in.irId) +
                                   ": COMMENT literal '@NONE' collides with the missing-value sentinel");
            }
        }
        ir_schema::Violation v;
        if (!ir_schema::validateProgram(instructions, formatTag, context, v)) {
            std::string where = (v.index >= 0) ? "IR instruction " + std::to_string(v.index) + ": " : "";
            return recordError("FATAL_IO_INVARIANT_VIOLATION", where + v.message);
        }

        errno = 0;
        std::ofstream out(outputIrPath, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return recordError("", formatOsError("open output file", outputIrPath, errno));
        }

        // Header block (Sections 5.1 Rule 6 & 5.5)
        out << "@FORMAT | " << formatTag << " | v1.0\n";
        out << "@SOURCE | " << serializeClassA(sourceFilename) << '\n';
        out << "@TOTAL_IR_INSTRS | " << instructions.size() << '\n';
        out << "# IR_ID | OPCODE | DATA_TYPE | DEST | ARG1 | ARG2 | AST_NODE_ID | COMMENT\n";

        for (const IRInstruction& in : instructions) {
            out << in.irId << " | " << in.opcode << " | " << in.dataType << " | " << in.dest << " | "
                << in.arg1 << " | " << in.arg2 << " | " << in.astNodeId << " | "
                << serializeClassA(in.comment) << '\n';
        }
        out << "@END_FILE\n";

        errno = 0;
        out.flush();
        if (!out.good()) {
            const int flushErr = errno;
            out.close();
            return recordError("", formatOsError("write/flush output file", outputIrPath, flushErr));
        }
        errno = 0;
        out.close();
        if (out.fail()) {
            return recordError("", formatOsError("close output file", outputIrPath, errno));
        }
        return true;
    } catch (const std::exception& ex) {
        return recordError("", std::string("Unexpected runtime exception while writing '") +
                                   outputIrPath + "': " + ex.what());
    } catch (...) {
        return recordError("", "Unknown runtime exception while writing '" + outputIrPath + "'");
    }
}
