#include "asm_reader.h"

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <sstream>
#include <vector>

#include "sym_schema.h"

namespace {

enum class Stage { ExpectFormat, ExpectSource, ExpectTotal, Body, AfterEndFile };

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

// Signed offset with an explicit sign: ^[+-][0-9]+$ (Section 5.1 Class N)
bool parseSignedOffset(const std::string& field, int& outVal) {
    if (field.size() < 2 || (field[0] != '+' && field[0] != '-') || field[1] == '-') {
        return false;
    }
    return parseStrictInt(field[0] == '+' ? field.substr(1) : field, outVal);
}

std::string rtrimSpaces(const std::string& s) {
    std::size_t end = s.size();
    while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t')) {
        --end;
    }
    return s.substr(0, end);
}

} // namespace

const AsmModule& AsmReader::getModule() const {
    return module_;
}

bool AsmReader::hasError() const {
    return hasError_;
}

const std::string& AsmReader::getErrorCode() const {
    return errorCode_;
}

const std::string& AsmReader::getErrorMessage() const {
    return errorMessage_;
}

int AsmReader::getErrorLine() const {
    return errorLine_;
}

bool AsmReader::fail(const std::string& code, int fileLine, const std::string& detail) {
    module_ = AsmModule();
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

bool AsmReader::read(const std::string& inputAsmPath, const asm_schema::Context& context) {
    module_ = AsmModule();
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
    errorLine_ = 0;

    const std::string fmt = "FATAL_IO_FORMAT_MISMATCH";
    const std::string inv = "FATAL_IO_INVARIANT_VIOLATION";
    const std::string esc = "FATAL_IO_MALFORMED_ESCAPE";

    try {
        errno = 0;
        std::ifstream in(inputAsmPath, std::ios::in | std::ios::binary);
        if (!in.is_open()) {
            return fail("", 0, formatOsError("open input file", inputAsmPath, errno));
        }

        AsmModule m;
        Stage stage = Stage::ExpectFormat;
        int expectedTotal = 0;
        int totalLine = 0;
        int lineNum = 0;
        std::vector<int> recordLines;

        std::string rawLine;
        while (std::getline(in, rawLine)) {
            ++lineNum;
            if (lineNum == 1 && rawLine.size() >= 3 && static_cast<unsigned char>(rawLine[0]) == 0xEF &&
                static_cast<unsigned char>(rawLine[1]) == 0xBB && static_cast<unsigned char>(rawLine[2]) == 0xBF) {
                return fail(fmt, 1, "UTF-8 BOM is not allowed; .asm files must be UTF-8 without BOM");
            }
            if (!rawLine.empty() && rawLine.back() == '\r') {
                rawLine.pop_back();
            }
            if (rawLine.empty() || rawLine.compare(0, 3, "; #") == 0) {
                continue;  // uncounted empty and comment lines (Section 5.1 Rule 5)
            }
            const std::size_t semi = rawLine.find(';');
            if (semi == std::string::npos) {
                return fail(fmt, lineNum, "line has no '; @' metadata: '" + rawLine + "'");
            }
            const std::string nasm = rtrimSpaces(rawLine.substr(0, semi));
            const std::vector<std::string> f = splitPipeFramedLine(rawLine.substr(semi));
            const std::string& kind = f[0];
            const bool isMeta = nasm.empty() && kind.compare(0, 3, "; @") == 0 && kind != "; @DIR" &&
                                kind != "; @LBL" && kind != "; @INS";

            if (stage == Stage::ExpectFormat) {
                if (!isMeta || f.size() != 3 || kind != "; @FORMAT" || !asm_schema::isValidTag(f[1]) || f[2] != "v1.0") {
                    return fail(fmt, lineNum, "Expected header '; @FORMAT | <ICC_*_ASM tag> | v1.0'");
                }
                m.format = f[1];
                stage = Stage::ExpectSource;
                continue;
            }
            if (stage == Stage::ExpectSource) {
                if (!isMeta || f.size() != 2 || kind != "; @SOURCE" || f[1].empty()) {
                    return fail(fmt, lineNum, "Expected header '; @SOURCE | <source>'");
                }
                if (f[1] != "@NONE" && !unescapeClassA(f[1], m.source)) {
                    return fail(esc, lineNum, "Malformed percent-escape sequence in @SOURCE header");
                }
                stage = Stage::ExpectTotal;
                continue;
            }
            if (stage == Stage::ExpectTotal) {
                if (!isMeta || f.size() != 2 || kind != "; @TOTAL_RECORDS" || !parseStrictInt(f[1], expectedTotal) ||
                    expectedTotal < 0) {
                    return fail(fmt, lineNum, "Expected header '; @TOTAL_RECORDS | <M>'");
                }
                totalLine = lineNum;
                stage = Stage::Body;
                continue;
            }
            if (stage == Stage::AfterEndFile) {
                return fail(fmt, lineNum, "Unexpected non-comment data after '; @END_FILE'");
            }

            // ---- Stage::Body: memory map, counted records, footer ----
            if (isMeta) {
                if (kind == "; @END_FILE" && f.size() == 1) {
                    stage = Stage::AfterEndFile;
                    continue;
                }
                const bool memLine = kind == "; @MEM_STRUCT" || kind == "; @MEM_FUNC" || kind == "; @MEM_SYM" ||
                                     kind == "; @MEM_TEMP";
                if (!memLine) {
                    return fail(fmt, lineNum, "Unknown metadata line '" + kind + "'");
                }
                if (!m.records.empty()) {
                    return fail(fmt, lineNum, "memory-map line after the first counted record");
                }
                if (kind == "; @MEM_STRUCT") {
                    MemStructInfo s;
                    if (f.size() != 4 || !sym_schema::isClassBField(f[1]) || !parseStrictInt(f[2], s.totalSlotBytes) ||
                        !asm_schema::isClassCField(f[3])) {
                        return fail(fmt, lineNum, "Expected '; @MEM_STRUCT | STRUCT_NAME | TOTAL_SLOT_BYTES | FIELD_LAYOUT'");
                    }
                    s.structName = f[1];
                    s.fieldLayout = f[3];
                    m.memStructs.push_back(s);
                } else if (kind == "; @MEM_FUNC") {
                    MemFuncInfo fn;
                    if (f.size() != 3 || !sym_schema::isClassBField(f[1]) || !parseStrictInt(f[2], fn.stackFrameBytes)) {
                        return fail(fmt, lineNum, "Expected '; @MEM_FUNC | FUNC_NAME | STACK_FRAME_BYTES'");
                    }
                    fn.funcName = f[1];
                    m.memFuncs.push_back(fn);
                } else if (kind == "; @MEM_SYM") {
                    MemSymInfo s;
                    if (f.size() != 6 || !parseStrictInt(f[1], s.symId) || !sym_schema::isClassBField(f[2]) ||
                        !sym_schema::isClassBField(f[3]) || !parseStrictInt(f[4], s.archByteSize) ||
                        !parseSignedOffset(f[5], s.ebpOffset)) {
                        return fail(fmt, lineNum,
                                    "Expected '; @MEM_SYM | SYM_ID | IDENT_NAME | ENCLOSING_FUNC | ARCH_BYTE_SIZE | EBP_OFFSET'");
                    }
                    s.identName = f[2];
                    s.enclosingFunc = f[3];
                    m.memSyms.push_back(s);
                } else {
                    MemTempInfo t;
                    if (f.size() != 5 || !asm_schema::isClassDField(f[1]) || !sym_schema::isClassBField(f[2]) ||
                        !parseStrictInt(f[3], t.archByteSize) || !parseSignedOffset(f[4], t.ebpOffset)) {
                        return fail(fmt, lineNum,
                                    "Expected '; @MEM_TEMP | TEMP_NAME | ENCLOSING_FUNC | ARCH_BYTE_SIZE | EBP_OFFSET'");
                    }
                    t.tempName = f[1];
                    t.enclosingFunc = f[2];
                    m.memTemps.push_back(t);
                }
                continue;
            }

            AsmRecord r;
            std::size_t expectedFields = 0;
            if (kind == "; @DIR") {
                r.recKind = "DIR";
                expectedFields = 5;
            } else if (kind == "; @LBL") {
                r.recKind = "LBL";
                expectedFields = 7;
            } else if (kind == "; @INS") {
                r.recKind = "INS";
                expectedFields = 8;
            } else {
                return fail(fmt, lineNum, "Expected a '; @DIR', '; @LBL' or '; @INS' record, found '" + kind + "'");
            }
            if (f.size() != expectedFields) {
                return fail(fmt, lineNum, "@" + r.recKind + " record must have " + std::to_string(expectedFields) +
                                          " fields, found " + std::to_string(f.size()));
            }
            if (m.records.size() >= static_cast<std::size_t>(expectedTotal)) {
                return fail("FATAL_IO_COUNT_MISMATCH", lineNum,
                            "More records than declared in @TOTAL_RECORDS (" + std::to_string(expectedTotal) + ")");
            }
            if (!parseStrictInt(f[1], r.recId)) {
                return fail(fmt, lineNum, "Malformed REC_ID field: '" + f[1] + "'");
            }
            r.nasmText = nasm;
            r.field3 = "@NONE";
            r.dataType = "@NONE";
            r.field1 = f[2];
            r.field2 = f[3];
            if (r.recKind == "LBL") {
                r.field3 = f[4];
                if (!parseStrictInt(f[5], r.astNodeId)) {
                    return fail(fmt, lineNum, "Malformed AST_NODE_ID field: '" + f[5] + "'");
                }
            } else if (r.recKind == "INS") {
                r.field3 = f[4];
                r.dataType = f[5];
                if (!sym_schema::isClassBField(r.dataType)) {
                    return fail(fmt, lineNum, "Invalid Class B DATA_TYPE syntax: '" + r.dataType + "'");
                }
                if (!parseStrictInt(f[6], r.astNodeId)) {
                    return fail(fmt, lineNum, "Malformed AST_NODE_ID field: '" + f[6] + "'");
                }
            }
            for (const std::string* d : {&r.field1, &r.field2, &r.field3}) {
                if (!asm_schema::isClassDField(*d)) {
                    return fail(fmt, lineNum, "Invalid Class D field syntax: '" + *d + "'");
                }
            }
            const std::string& comment = f.back();
            if (comment.empty()) {
                return fail(fmt, lineNum, "COMMENT field is empty (use @NONE)");
            }
            if (comment != "@NONE" && !unescapeClassA(comment, r.comment)) {
                return fail(esc, lineNum, "Malformed percent-escape sequence in COMMENT field");
            }
            const int expectedId = static_cast<int>(m.records.size());
            if (r.recId != expectedId) {
                return fail(inv, lineNum, "Expected REC_ID " + std::to_string(expectedId) + ", found " +
                                          std::to_string(r.recId));
            }
            m.records.push_back(r);
            recordLines.push_back(lineNum);
        }

        if (in.bad()) {
            return fail("", lineNum, formatOsError("read input file", inputAsmPath, errno));
        }
        if (stage == Stage::ExpectFormat || stage == Stage::ExpectSource || stage == Stage::ExpectTotal) {
            return fail(fmt, lineNum, "Incomplete or missing required .asm header block");
        }
        if (stage != Stage::AfterEndFile) {
            return fail("FATAL_IO_MISSING_END_FILE", lineNum, "Reached end of file without encountering '; @END_FILE'");
        }
        if (m.records.size() != static_cast<std::size_t>(expectedTotal)) {
            return fail("FATAL_IO_COUNT_MISMATCH", totalLine, "Expected " + std::to_string(expectedTotal) +
                                                              " record(s), found " + std::to_string(m.records.size()));
        }
        asm_schema::Violation v;
        if (!asm_schema::validateModule(m, context, v)) {
            const int line = (v.index >= 0 && static_cast<std::size_t>(v.index) < recordLines.size())
                                 ? recordLines[static_cast<std::size_t>(v.index)]
                                 : totalLine;
            return fail(inv, line, v.message);
        }
        module_ = m;
        return true;
    } catch (const std::exception& ex) {
        return fail("", 0, std::string("Unexpected runtime exception while reading '") + inputAsmPath + "': " + ex.what());
    } catch (...) {
        return fail("", 0, "Unknown runtime exception while reading '" + inputAsmPath + "'");
    }
}
