#include "linker.h"

#include <cstddef>
#include <exception>
#include <map>
#include <set>
#include <sstream>
#include <utility>

#include "asm_reader.h"
#include "asm_schema.h"
#include "asm_writer.h"
#include "sym.h"
#include "sym_reader.h"

namespace {

struct LinkError {
    std::string code;
    std::string detail;
};

[[noreturn]] void linkError(const std::string& kind, const std::string& detail) {
    throw LinkError{"LINKER_ERROR_" + kind, detail};
}

bool isJump(const std::string& op) {
    static const std::set<std::string> kJumps = {"je", "jne", "jl", "jg", "jle", "jge", "jb", "ja", "jbe", "jae", "jmp"};
    return kJumps.count(op) != 0;
}

std::string signature(const FunctionInfo& f) {
    std::string s = "fn " + f.returnType + " " + f.funcName + " (";
    for (std::size_t i = 0; i < f.params.size(); ++i) {
        s += (i ? " , " : " ") + f.params[i].paramType;
    }
    return s + " )";
}

std::string layout(const StructInfo& s) {
    std::string out = "struct " + s.structName + " {";
    for (const FieldInfo& f : s.fields) {
        out += " " + f.fieldType + " " + f.fieldName + ";";
    }
    return out + " }";
}

bool sameFunction(const FunctionInfo& a, const FunctionInfo& b) {
    if (a.returnType != b.returnType || a.params.size() != b.params.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.params.size(); ++i) {
        if (a.params[i].paramType != b.params[i].paramType) {
            return false;
        }
    }
    return true;
}

bool sameStruct(const StructInfo& a, const StructInfo& b) {
    if (a.fields.size() != b.fields.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.fields.size(); ++i) {
        if (a.fields[i].fieldName != b.fields[i].fieldName || a.fields[i].fieldType != b.fields[i].fieldType) {
            return false;
        }
    }
    return true;
}

AsmRecord record(const std::string& kind, const std::string& f1, const std::string& f2, const std::string& f3,
                 const std::string& dt, int node, const std::string& comment) {
    AsmRecord r;
    r.recKind = kind;
    r.field1 = f1;
    r.field2 = f2;
    r.field3 = f3;
    r.dataType = dt;
    r.astNodeId = node;
    r.comment = comment;
    return r;
}

} // namespace

bool Linker::link(const std::vector<Unit>& units) {
    reset();
    if (units.empty()) {
        return fail("", "no module to link", false);
    }
    // ---- Read every module from disk -------------------------------------------
    std::vector<SymbolTable> tables;
    std::vector<AsmModule> mods;
    std::vector<std::string> sources;
    for (const Unit& u : units) {
        SymReader sr;
        if (!sr.read(u.symPath)) {
            return fail(sr.getErrorCode(), sr.getErrorMessage(), false);
        }
        AsmReader ar;
        if (!ar.read(u.opt2Path)) {
            return fail(ar.getErrorCode(), ar.getErrorMessage(), false);
        }
        if (ar.getModule().format != "ICC_OPT2_ASM") {
            return fail("FATAL_IO_INVARIANT_VIOLATION", "the Linker reads .opt2.asm (ICC_OPT2_ASM) files, found " +
                                                        ar.getModule().format + " in '" + u.opt2Path + "'");
        }
        if (ar.getModule().source != sr.getSourceFilename()) {
            return fail("FATAL_IO_INVARIANT_VIOLATION", "'" + u.opt2Path + "' (@SOURCE " + ar.getModule().source +
                                                        ") and '" + u.symPath + "' (@SOURCE " + sr.getSourceFilename() +
                                                        ") describe different modules");
        }
        tables.push_back(sr.getSymbolTable());
        mods.push_back(ar.getModule());
        sources.push_back(sr.getSourceFilename());
    }
    std::string program;
    for (std::size_t m = 0; m < sources.size(); ++m) {
        program += (m ? "," : "") + sources[m];
    }

    try {
        // ---- Rule 1: cross-file verification from .sym Sections 1-2 ---------------
        std::map<std::string, std::pair<std::size_t, const FunctionInfo*>> funcDefs;
        std::map<std::string, std::pair<std::size_t, const StructInfo*>> structDefs;
        int mains = 0;
        for (std::size_t m = 0; m < tables.size(); ++m) {
            for (const StructInfo& s : tables[m].structs) {
                if (s.isExternal) continue;
                const auto it = structDefs.find(s.structName);
                if (it != structDefs.end()) {
                    linkError("DUPLICATE_DEFINITION", "struct " + s.structName + " is defined in both " +
                                                      sources[it->second.first] + " and " + sources[m]);
                }
                structDefs[s.structName] = std::make_pair(m, &s);
            }
            for (const FunctionInfo& f : tables[m].functions) {
                if (f.isExternal) continue;
                const auto it = funcDefs.find(f.funcName);
                if (it != funcDefs.end()) {
                    linkError(f.funcName == "main" ? "MULTIPLE_MAIN" : "DUPLICATE_DEFINITION",
                              "function " + f.funcName + " is defined in both " + sources[it->second.first] + " and " +
                                  sources[m]);
                }
                funcDefs[f.funcName] = std::make_pair(m, &f);
                if (f.funcName == "main" && f.returnType == "int32" && f.params.empty()) {
                    ++mains;
                }
            }
        }
        if (mains == 0) {
            linkError("MISSING_MAIN", "no module defines fn int32 main ( )");
        }
        for (std::size_t m = 0; m < tables.size(); ++m) {
            for (const StructInfo& s : tables[m].structs) {
                if (!s.isExternal) continue;
                const auto it = structDefs.find(s.structName);
                if (it == structDefs.end()) {
                    linkError("UNRESOLVED_EXTERNAL", sources[m] + " imports struct " + s.structName +
                                                     ", which no linked module defines");
                }
                if (!sameStruct(s, *it->second.second)) {
                    linkError("SIGNATURE_MISMATCH", sources[m] + " imports " + layout(s) + " but " +
                                                    sources[it->second.first] + " defines " + layout(*it->second.second));
                }
            }
            for (const FunctionInfo& f : tables[m].functions) {
                if (!f.isExternal) continue;
                const auto it = funcDefs.find(f.funcName);
                if (it == funcDefs.end()) {
                    linkError("UNRESOLVED_EXTERNAL", sources[m] + " imports " + signature(f) +
                                                     ", which no linked module defines");
                }
                if (!sameFunction(f, *it->second.second)) {
                    linkError("SIGNATURE_MISMATCH", sources[m] + " imports " + signature(f) + " but " +
                                                    sources[it->second.first] + " defines " +
                                                    signature(*it->second.second));
                }
            }
        }

        // ---- Rules 2-6: merge -------------------------------------------------------
        module_.format = "ICC_LINKED_ASM";
        module_.source = program;
        std::set<std::string> structNames;
        for (const AsmModule& a : mods) {
            for (const MemStructInfo& s : a.memStructs) {
                if (structNames.insert(s.structName).second) {
                    module_.memStructs.push_back(s);
                }
            }
            module_.memFuncs.insert(module_.memFuncs.end(), a.memFuncs.begin(), a.memFuncs.end());
            for (MemSymInfo s : a.memSyms) {
                s.symId = static_cast<int>(module_.memSyms.size());
                module_.memSyms.push_back(s);
            }
            module_.memTemps.insert(module_.memTemps.end(), a.memTemps.begin(), a.memTemps.end());
        }

        std::vector<AsmRecord>& out = module_.records;
        out.push_back(record("DIR", "SECTION", ".text", "@NONE", "@NONE", -1, "merged code section"));
        out.push_back(record("DIR", "EXTERN", "_ExitProcess@4", "@NONE", "@NONE", -1, "Win32 kernel32 process exit API"));
        out.push_back(record("DIR", "GLOBAL", "_start", "@NONE", "@NONE", -1, "PE32 entry point symbol"));
        std::set<std::string> globals;
        for (const AsmModule& a : mods) {
            for (const AsmRecord& r : a.records) {
                if (r.recKind == "DIR" && r.field1 == "GLOBAL" && globals.insert(r.field2).second) {
                    out.push_back(record("DIR", "GLOBAL", r.field2, "@NONE", "@NONE", -1,
                                         r.field2 == "main" ? "Citu main function" : "Citu function " + r.field2));
                }
            }
        }
        // EXTERN directives of symbols no module defines (none for a checked Citu
        // program; kept for completeness), once each
        std::set<std::string> externs;
        for (const AsmModule& a : mods) {
            for (const AsmRecord& r : a.records) {
                if (r.recKind == "DIR" && r.field1 == "EXTERN" && funcDefs.count(r.field2) == 0 &&
                    r.field2 != "_ExitProcess@4" && externs.insert(r.field2).second) {
                    out.push_back(r);
                }
            }
        }
        for (std::size_t m = 0; m < mods.size(); ++m) {
            const std::string prefix = "M" + std::to_string(m) + "_";
            std::string func;
            for (AsmRecord r : mods[m].records) {
                if (r.recKind == "DIR") {
                    continue;   // section / global / extern are consolidated in the header
                }
                if (r.recKind == "LBL" && r.field2 == "FUNC_ENTRY") {
                    func = r.field1;
                    if (func == "main") {
                        r.comment = "main entry point";
                    }
                } else if (r.recKind == "LBL") {
                    r.field1 = prefix + r.field1;          // module-local branch target (rule 4)
                } else if (isJump(r.field1)) {
                    r.field2 = prefix + r.field2;
                } else if (r.field1 == "ret" && func == "main") {
                    r.comment = "return to _start";
                }
                out.push_back(r);
            }
        }
        out.push_back(record("LBL", "_start", "FUNC_ENTRY", "_start", "@NONE", -1, "Windows PE32 entry point"));
        out.push_back(record("INS", "call", "main", "@NONE", "int32", -1, "invoke Citu main"));
        out.push_back(record("INS", "push", "eax", "@NONE", "int32", -1, "pass eax as uExitCode"));
        out.push_back(record("INS", "call", "_ExitProcess@4", "@NONE", "khali", -1, "terminate the Win32 process"));
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i].recId = static_cast<int>(i);
            out[i].nasmText = asm_schema::canonicalText(out[i]);
        }
        asm_schema::Violation v;
        if (!asm_schema::validateModule(module_, asm_schema::Context(), v)) {
            throw LinkError{"FATAL_IO_INVARIANT_VIOLATION", "internal error: linked assembly violates the .asm schema "
                                                            "at record " + std::to_string(v.index) + ": " + v.message};
        }
    } catch (const LinkError& e) {
        return fail(e.code, "in " + program + ": " + e.detail);
    } catch (const std::exception& ex) {
        return fail("", std::string("Unexpected runtime exception while linking: ") + ex.what());
    }
    linked_ = true;
    return true;
}

bool Linker::writeLinked(const std::string& outputPath) {
    if (!linked_) {
        hasError_ = true;
        errorCode_.clear();
        errorMessage_ = "writeLinked() requires a preceding successful link()";
        return false;
    }
    AsmWriter writer;
    if (!writer.write(outputPath, module_)) {
        hasError_ = true;
        errorCode_ = writer.getErrorCode();
        errorMessage_ = writer.getErrorMessage();
        return false;
    }
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
    return true;
}

const AsmModule& Linker::getModule() const { return module_; }
bool Linker::hasError() const { return hasError_; }
const std::string& Linker::getErrorCode() const { return errorCode_; }
const std::string& Linker::getErrorMessage() const { return errorMessage_; }

void Linker::reset() {
    module_ = AsmModule();
    linked_ = false;
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
}

bool Linker::fail(const std::string& code, const std::string& detail, bool decorate) {
    reset();
    hasError_ = true;
    errorCode_ = code;
    errorMessage_ = (decorate && !code.empty()) ? code + " " + detail : detail;
    return false;
}
