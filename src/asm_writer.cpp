#include "asm_writer.h"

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

// Signed offsets carry an explicit sign (Section 5.1 Class N)
std::string signedOffset(int v) {
    return (v >= 0 ? "+" : "") + std::to_string(v);
}

std::string formatOsError(const std::string& action, const std::string& path, int errNum) {
    std::ostringstream oss;
    oss << "OS I/O error: failed to " << action << " '" << path << "'";
    if (errNum != 0) {
        oss << " (" << std::strerror(errNum) << ")";
    }
    return oss.str();
}

std::string padded(const std::string& nasm) {
    const std::size_t width = AsmWriter::kCommentColumn;
    return nasm + std::string(nasm.size() < width ? width - nasm.size() : 1, ' ');
}

} // namespace

bool AsmWriter::hasError() const {
    return hasError_;
}

const std::string& AsmWriter::getErrorCode() const {
    return errorCode_;
}

const std::string& AsmWriter::getErrorMessage() const {
    return errorMessage_;
}

bool AsmWriter::recordError(const std::string& code, const std::string& message) {
    hasError_ = true;
    errorCode_ = code;
    errorMessage_ = message;
    return false;
}

bool AsmWriter::write(const std::string& outputAsmPath, const AsmModule& m, const asm_schema::Context& context) {
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();

    const std::string inv = "FATAL_IO_INVARIANT_VIOLATION";
    try {
        if (m.source == "@NONE") {
            return recordError(inv, "Source filename literal '@NONE' collides with the v1.4 missing-value sentinel");
        }
        for (const AsmRecord& r : m.records) {
            if (r.comment == "@NONE") {
                return recordError(inv, "record " + std::to_string(r.recId) +
                                        ": COMMENT literal '@NONE' collides with the missing-value sentinel");
            }
        }
        asm_schema::Violation v;
        if (!asm_schema::validateModule(m, context, v)) {
            const std::string where = (v.index >= 0) ? "record " + std::to_string(v.index) + ": " : "";
            return recordError(inv, where + v.message);
        }

        errno = 0;
        std::ofstream out(outputAsmPath, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return recordError("", formatOsError("open output file", outputAsmPath, errno));
        }

        out << "; @FORMAT | " << m.format << " | v1.0\n";
        out << "; @SOURCE | " << serializeClassA(m.source) << '\n';
        out << "; @TOTAL_RECORDS | " << m.records.size() << '\n';
        for (const MemStructInfo& s : m.memStructs) {
            out << "; @MEM_STRUCT | " << s.structName << " | " << s.totalSlotBytes << " | " << s.fieldLayout << '\n';
        }
        for (const MemFuncInfo& f : m.memFuncs) {
            out << "; @MEM_FUNC | " << f.funcName << " | " << f.stackFrameBytes << '\n';
        }
        for (const MemSymInfo& s : m.memSyms) {
            out << "; @MEM_SYM | " << s.symId << " | " << s.identName << " | " << s.enclosingFunc << " | "
                << s.archByteSize << " | " << signedOffset(s.ebpOffset) << '\n';
        }
        for (const MemTempInfo& t : m.memTemps) {
            out << "; @MEM_TEMP | " << t.tempName << " | " << t.enclosingFunc << " | " << t.archByteSize << " | "
                << signedOffset(t.ebpOffset) << '\n';
        }
        for (const AsmRecord& r : m.records) {
            out << padded(r.nasmText) << "; @" << r.recKind << " | " << r.recId << " | ";
            if (r.recKind == "DIR") {
                out << r.field1 << " | " << r.field2;
            } else if (r.recKind == "LBL") {
                out << r.field1 << " | " << r.field2 << " | " << r.field3 << " | " << r.astNodeId;
            } else {
                out << r.field1 << " | " << r.field2 << " | " << r.field3 << " | " << r.dataType << " | " << r.astNodeId;
            }
            out << " | " << serializeClassA(r.comment) << '\n';
        }
        out << "; @END_FILE\n";

        errno = 0;
        out.flush();
        if (!out.good()) {
            const int flushErr = errno;
            out.close();
            return recordError("", formatOsError("write/flush output file", outputAsmPath, flushErr));
        }
        errno = 0;
        out.close();
        if (out.fail()) {
            return recordError("", formatOsError("close output file", outputAsmPath, errno));
        }
        return true;
    } catch (const std::exception& ex) {
        return recordError("", std::string("Unexpected runtime exception while writing '") + outputAsmPath + "': " +
                                   ex.what());
    } catch (...) {
        return recordError("", "Unknown runtime exception while writing '" + outputAsmPath + "'");
    }
}
