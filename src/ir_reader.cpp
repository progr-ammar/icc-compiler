#include "ir_reader.h"

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <sstream>

#include "sym_schema.h"

namespace {

enum class Stage { ExpectFormat, ExpectSource, ExpectTotal, ReadRecords, AfterEndFile };

std::string formatOsError(const std::string& action, const std::string& path, int errNum) {
    std::ostringstream oss;
    oss << "OS I/O error: failed to " << action << " '" << path << "'";
    if (errNum != 0) {
        oss << " (" << std::strerror(errNum) << ")";
    }
    return oss.str();
}

// Section 5.1 Rule 2: split on raw '|', remove at most one trailing space (all but
// the last field) and at most one leading space (all but the first field).
std::vector<std::string> splitPipeFramedLine(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t bar = line.find('|', start);
        if (bar == std::string::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, bar - start));
        start = bar + 1;
    }
    const std::size_t count = fields.size();
    for (std::size_t i = 0; i < count; ++i) {
        std::string& f = fields[i];
        if (i > 0 && !f.empty() && f.front() == ' ') {
            f.erase(0, 1);
        }
        if (i + 1 < count && !f.empty() && f.back() == ' ') {
            f.pop_back();
        }
    }
    return fields;
}

// Section 5.1 Rule 3: single-pass Class A decoding (%25 %7C %0A %0D only)
bool unescapeClassA(const std::string& encoded, std::string& out) {
    out.clear();
    std::size_t i = 0;
    while (i < encoded.size()) {
        if (encoded[i] != '%') {
            out.push_back(encoded[i++]);
            continue;
        }
        if (i + 2 >= encoded.size()) {
            return false;
        }
        const char h1 = encoded[i + 1];
        const char h2 = encoded[i + 2];
        if (h1 == '2' && h2 == '5') {
            out.push_back('%');
        } else if (h1 == '7' && h2 == 'C') {
            out.push_back('|');
        } else if (h1 == '0' && h2 == 'A') {
            out.push_back('\n');
        } else if (h1 == '0' && h2 == 'D') {
            out.push_back('\r');
        } else {
            return false;
        }
        i += 3;
    }
    return true;
}

// Class N: ^-?[0-9]+$ within int range
bool parseStrictInt(const std::string& field, int& outVal) {
    if (field.empty()) {
        return false;
    }
    std::size_t pos = 0;
    bool negative = false;
    if (field[0] == '-') {
        negative = true;
        pos = 1;
        if (pos == field.size()) {
            return false;
        }
    }
    long long acc = 0;
    for (; pos < field.size(); ++pos) {
        const char c = field[pos];
        if (c < '0' || c > '9') {
            return false;
        }
        acc = acc * 10 + (c - '0');
        if (acc > 2147483648LL) {
            return false;
        }
    }
    const long long v = negative ? -acc : acc;
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) {
        return false;
    }
    outVal = static_cast<int>(v);
    return true;
}

} // namespace

const std::vector<IRInstruction>& IrReader::getInstructions() const {
    return instructions_;
}

const std::string& IrReader::getFormatTag() const {
    return formatTag_;
}

const std::string& IrReader::getSourceFilename() const {
    return sourceFilename_;
}

bool IrReader::hasError() const {
    return hasError_;
}

const std::string& IrReader::getErrorCode() const {
    return errorCode_;
}

const std::string& IrReader::getErrorMessage() const {
    return errorMessage_;
}

int IrReader::getErrorLine() const {
    return errorLine_;
}

bool IrReader::fail(const std::string& code, int fileLine, const std::string& detail) {
    instructions_.clear();
    formatTag_.clear();
    sourceFilename_.clear();
    hasError_ = true;
    errorCode_ = code;
    errorLine_ = fileLine;
    std::ostringstream oss;
    if (!code.empty()) {
        oss << code;
        if (fileLine > 0) {
            oss << " (line " << fileLine << ")";
        }
        oss << ": ";
    }
    oss << detail;
    errorMessage_ = oss.str();
    return false;
}

bool IrReader::read(const std::string& inputIrPath, const ir_schema::Context& context) {
    instructions_.clear();
    formatTag_.clear();
    sourceFilename_.clear();
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
    errorLine_ = 0;

    const std::string fmt = "FATAL_IO_FORMAT_MISMATCH";
    const std::string inv = "FATAL_IO_INVARIANT_VIOLATION";

    try {
        errno = 0;
        std::ifstream in(inputIrPath, std::ios::in | std::ios::binary);
        if (!in.is_open()) {
            return fail("", 0, formatOsError("open input file", inputIrPath, errno));
        }

        Stage stage = Stage::ExpectFormat;
        int expectedTotal = 0;
        int totalLine = 0;
        int lineNum = 0;
        std::vector<int> recordLines;
        std::string tag;

        std::string rawLine;
        while (std::getline(in, rawLine)) {
            ++lineNum;
            if (lineNum == 1 && rawLine.size() >= 3 &&
                static_cast<unsigned char>(rawLine[0]) == 0xEF &&
                static_cast<unsigned char>(rawLine[1]) == 0xBB &&
                static_cast<unsigned char>(rawLine[2]) == 0xBF) {
                return fail(fmt, 1, "UTF-8 BOM is not allowed; .ir files must be UTF-8 without BOM");
            }
            if (!rawLine.empty() && rawLine.back() == '\r') {
                rawLine.pop_back();
            }
            if (rawLine.empty() || rawLine[0] == '#') {
                continue;  // uncounted empty and comment lines (Section 5.1 Rule 5)
            }
            const std::vector<std::string> f = splitPipeFramedLine(rawLine);

            if (stage == Stage::ExpectFormat) {
                if (f.size() != 3 || f[0] != "@FORMAT" || !ir_schema::isValidTag(f[1]) || f[2] != "v1.0") {
                    return fail(fmt, lineNum, "Expected header '@FORMAT | ICC_IR | v1.0' or '@FORMAT | ICC_OPT1_IR | v1.0'");
                }
                tag = f[1];
                stage = Stage::ExpectSource;
                continue;
            }
            if (stage == Stage::ExpectSource) {
                if (f.size() != 2 || f[0] != "@SOURCE" || f[1].empty()) {
                    return fail(fmt, lineNum, "Expected header '@SOURCE | <source_filename>'");
                }
                if (f[1] != "@NONE" && !unescapeClassA(f[1], sourceFilename_)) {
                    return fail("FATAL_IO_MALFORMED_ESCAPE", lineNum, "Malformed percent-escape sequence in @SOURCE header");
                }
                stage = Stage::ExpectTotal;
                continue;
            }
            if (stage == Stage::ExpectTotal) {
                if (f.size() != 2 || f[0] != "@TOTAL_IR_INSTRS" || !parseStrictInt(f[1], expectedTotal)) {
                    return fail(fmt, lineNum, "Expected header '@TOTAL_IR_INSTRS | <N>'");
                }
                if (expectedTotal < 1) {
                    return fail(inv, lineNum, "@TOTAL_IR_INSTRS must be at least 1");
                }
                totalLine = lineNum;
                stage = Stage::ReadRecords;
                continue;
            }
            if (stage == Stage::AfterEndFile) {
                return fail(fmt, lineNum, "Unexpected non-comment data after @END_FILE");
            }

            // ---- Stage::ReadRecords ----
            if (f.size() == 1 && f[0] == "@END_FILE") {
                stage = Stage::AfterEndFile;
                continue;
            }
            if (f.size() != 8) {
                return fail(fmt, lineNum, "Expected 8-field IR record or '@END_FILE', found " +
                                          std::to_string(f.size()) + " field(s)");
            }
            if (instructions_.size() >= static_cast<std::size_t>(expectedTotal)) {
                return fail("FATAL_IO_COUNT_MISMATCH", lineNum, "More IR records than declared in @TOTAL_IR_INSTRS (" +
                                                                std::to_string(expectedTotal) + ")");
            }
            IRInstruction ins;
            if (!parseStrictInt(f[0], ins.irId)) {
                return fail(fmt, lineNum, "Malformed IR_ID field: '" + f[0] + "'");
            }
            if (!parseStrictInt(f[6], ins.astNodeId)) {
                return fail(fmt, lineNum, "Malformed AST_NODE_ID field: '" + f[6] + "'");
            }
            static const char* const kNames[5] = {"OPCODE", "DATA_TYPE", "DEST", "ARG1", "ARG2"};
            for (int k = 0; k < 5; ++k) {
                if (!sym_schema::isClassBField(f[static_cast<std::size_t>(k + 1)])) {
                    return fail(fmt, lineNum, std::string("Invalid Class B ") + kNames[k] + " syntax: '" +
                                              f[static_cast<std::size_t>(k + 1)] + "'");
                }
            }
            if (f[7].empty()) {
                return fail(fmt, lineNum, "COMMENT field is empty (use @NONE)");
            }
            if (f[7] != "@NONE" && !unescapeClassA(f[7], ins.comment)) {
                return fail("FATAL_IO_MALFORMED_ESCAPE", lineNum, "Malformed percent-escape sequence in COMMENT field");
            }
            const int expectedId = static_cast<int>(instructions_.size());
            if (ins.irId != expectedId) {
                return fail(inv, lineNum, "Expected IR_ID " + std::to_string(expectedId) + ", found " +
                                          std::to_string(ins.irId));
            }
            ins.opcode = f[1];
            ins.dataType = f[2];
            ins.dest = f[3];
            ins.arg1 = f[4];
            ins.arg2 = f[5];
            instructions_.push_back(ins);
            recordLines.push_back(lineNum);
        }

        if (in.bad()) {
            return fail("", lineNum, formatOsError("read input file", inputIrPath, errno));
        }
        if (stage == Stage::ExpectFormat || stage == Stage::ExpectSource || stage == Stage::ExpectTotal) {
            return fail(fmt, lineNum, "Incomplete or missing required .ir header block");
        }
        if (stage != Stage::AfterEndFile) {
            return fail("FATAL_IO_MISSING_END_FILE", lineNum, "Reached end of file without encountering '@END_FILE'");
        }
        if (instructions_.size() != static_cast<std::size_t>(expectedTotal)) {
            return fail("FATAL_IO_COUNT_MISMATCH", totalLine, "Expected " + std::to_string(expectedTotal) +
                                                              " IR record(s), found " + std::to_string(instructions_.size()));
        }

        ir_schema::Violation v;
        if (!ir_schema::validateProgram(instructions_, tag, context, v)) {
            const int line = (v.index >= 0 && static_cast<std::size_t>(v.index) < recordLines.size())
                                 ? recordLines[static_cast<std::size_t>(v.index)]
                                 : totalLine;
            return fail(inv, line, v.message);
        }
        formatTag_ = tag;
        return true;
    } catch (const std::exception& ex) {
        return fail("", 0, std::string("Unexpected runtime exception while reading '") + inputIrPath + "': " + ex.what());
    } catch (...) {
        return fail("", 0, "Unknown runtime exception while reading '" + inputIrPath + "'");
    }
}
