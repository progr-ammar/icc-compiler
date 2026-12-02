#include "codegen1.h"

#include <cstddef>
#include <exception>
#include <set>
#include <sstream>

#include "asm_schema.h"
#include "asm_writer.h"
#include "ir_reader.h"
#include "ir_schema.h"
#include "sym_reader.h"

// Template rules (Section 5.6-A/D; inferences recorded in doc/IMPLEMENTATION_STATUS.md):
//   * Every IR instruction expands to one fixed record sequence; each record carries
//     the IR instruction's AST_NODE_ID. Frame-management records (push/pop ebp,
//     mov ebp/esp, sub/add esp) have DATA_TYPE @NONE; `call` carries the callee's
//     return type; every other record carries the IR DATA_TYPE (BOOL_COND, which is
//     not an assembly DATA_TYPE, is written @NONE).
//   * Loads by type (A5): dword mov / movsx word / movzx word / movzx byte; a
//     temporary is always a dword; a literal is `mov <reg>, <value>`.
//   * Arithmetic (A6): 32-bit add/sub/imul eax, ecx; 16-bit forms on ax/cx followed
//     by cwde (int16) or movzx eax, ax (uint16); division per Section 3.4 rule 3.

namespace {

struct GenError {
    std::string code;
    std::string detail;
};

[[noreturn]] void invariant(const std::string& detail) {
    throw GenError{"FATAL_IO_INVARIANT_VIOLATION", detail};
}

int archWidth(const std::string& type) {
    if (type == "int32" || type == "uint32") return 4;
    if (type == "int16" || type == "uint16") return 2;
    if (type == "char") return 1;
    invariant("type '" + type + "' has no architectural width");
}

bool isSigned(const std::string& type) {
    return type == "int16" || type == "int32";
}

bool is16(const std::string& type) {
    return type == "int16" || type == "uint16";
}

std::string asmType(const std::string& irType) {
    return irType == "BOOL_COND" ? "@NONE" : irType;
}

std::string address(int ebpOffset) {
    return ebpOffset >= 0 ? "[ebp + " + std::to_string(ebpOffset) + "]"
                          : "[ebp - " + std::to_string(-ebpOffset) + "]";
}

std::string listNames(const std::vector<std::string>& names) {
    std::string s;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i > 0) {
            s += (i + 1 == names.size()) ? " and " : ", ";
        }
        s += names[i];
    }
    return s;
}

const char* relText(const std::string& op) {
    if (op == "CMP_LT") return "<";
    if (op == "CMP_GT") return ">";
    if (op == "CMP_EQ") return "=";
    if (op == "CMP_NE") return "!=";
    if (op == "CMP_LE") return "<=";
    return ">=";
}

std::string setcc(const std::string& op, const std::string& type) {
    const bool s = isSigned(type);
    if (op == "CMP_LT") return s ? "setl" : "setb";
    if (op == "CMP_GT") return s ? "setg" : "seta";
    if (op == "CMP_LE") return s ? "setle" : "setbe";
    if (op == "CMP_GE") return s ? "setge" : "setae";
    if (op == "CMP_EQ") return "sete";
    return "setne";
}

} // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

bool CodeGen1::generate(const std::string& inputIrPath, const std::string& inputSymPath) {
    reset();
    SymReader symReader;
    if (!symReader.read(inputSymPath)) {
        return fail(symReader.getErrorCode(), symReader.getErrorMessage(), false);
    }
    table_ = symReader.getSymbolTable();
    totalAstNodes_ = static_cast<int>(table_.nodeTypes.size());   // == @TOTAL_NODES (Section 5.4 Rule 5)

    ir_schema::Context irContext;
    irContext.symbols = &table_;
    irContext.totalAstNodes = totalAstNodes_;
    IrReader irReader;
    if (!irReader.read(inputIrPath, irContext)) {
        return fail(irReader.getErrorCode(), irReader.getErrorMessage(), false);
    }
    ir_ = irReader.getInstructions();
    sourceFilename_ = irReader.getSourceFilename();
    if (symReader.getSourceFilename() != sourceFilename_) {
        return fail("FATAL_IO_INVARIANT_VIOLATION", ".sym @SOURCE '" + symReader.getSourceFilename() +
                                                    "' does not match .ir @SOURCE '" + sourceFilename_ + "'");
    }

    try {
        module_.format = "ICC_CG1_ASM";
        module_.source = sourceFilename_;
        computeLayout();

        emitDir("SECTION", ".text", "code section");
        std::set<std::string> called;
        for (const IRInstruction& in : ir_) {
            if (in.opcode == "CALL" || in.opcode == "CALL_VOID") {
                called.insert(parse(in.arg1).name);
            }
        }
        for (const FunctionInfo& f : table_.functions) {
            if (f.isExternal && called.count(f.funcName) != 0) {
                emitDir("EXTERN", f.funcName, "import symbol");
            }
        }
        for (std::size_t i = 0; i < ir_.size(); ++i) {
            lowerInstruction(i);
        }

        asm_schema::Context ctx;
        ctx.totalAstNodes = totalAstNodes_;
        asm_schema::Violation v;
        if (!asm_schema::validateModule(module_, ctx, v)) {
            invariant("internal error: generated assembly violates the .asm schema at record " +
                      std::to_string(v.index) + ": " + v.message);
        }
    } catch (const GenError& e) {
        return fail(e.code, e.detail);
    } catch (const std::exception& ex) {
        return fail("", std::string("Unexpected runtime exception during CodeGen 1: ") + ex.what());
    }
    generated_ = true;
    return true;
}

bool CodeGen1::writeAsm(const std::string& outputAsmPath) {
    if (!generated_) {
        hasError_ = true;
        errorCode_.clear();
        errorMessage_ = "writeAsm() requires a preceding successful generate()";
        return false;
    }
    asm_schema::Context ctx;
    ctx.totalAstNodes = totalAstNodes_;
    AsmWriter writer;
    if (!writer.write(outputAsmPath, module_, ctx)) {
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

const AsmModule& CodeGen1::getModule() const { return module_; }
const SymbolTable& CodeGen1::getLayout() const { return table_; }
bool CodeGen1::hasError() const { return hasError_; }
const std::string& CodeGen1::getErrorCode() const { return errorCode_; }
const std::string& CodeGen1::getErrorMessage() const { return errorMessage_; }

// ---------------------------------------------------------------------------
// State and diagnostics
// ---------------------------------------------------------------------------

void CodeGen1::reset() {
    table_ = SymbolTable();
    ir_.clear();
    sourceFilename_.clear();
    totalAstNodes_ = -1;
    module_ = AsmModule();
    generated_ = false;
    tempOffset_.clear();
    curFunc_.clear();
    curRetType_.clear();
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
}

bool CodeGen1::fail(const std::string& code, const std::string& detail, bool decorate) {
    const std::string source = sourceFilename_;
    reset();
    hasError_ = true;
    errorCode_ = code;
    std::ostringstream oss;
    if (decorate && !code.empty()) {
        oss << code;
        if (!source.empty()) {
            oss << " in " << source;
        }
        oss << ": ";
    }
    oss << detail;
    errorMessage_ = oss.str();
    return false;
}

// ---------------------------------------------------------------------------
// Phase 4 memory layout (Section 5.6-A4, B)
// ---------------------------------------------------------------------------

void CodeGen1::computeLayout() {
    // Structs: one 4-byte slot per field, in field order
    std::map<std::string, const StructInfo*> structByName;
    for (StructInfo& s : table_.structs) {
        std::string layout;
        for (FieldInfo& f : s.fields) {
            f.byteSize = archWidth(f.fieldType);
            f.slotOffset = 4 * f.fieldIndex;
            layout += (layout.empty() ? "" : ",") + f.fieldName + ":" + std::to_string(f.slotOffset) + ":" +
                      std::to_string(f.byteSize);
        }
        s.totalSlotBytes = 4 * static_cast<int>(s.fields.size());
        structByName[s.structName] = &s;
        module_.memStructs.push_back(MemStructInfo{s.structName, s.totalSlotBytes, layout});
    }

    // Functions in IR block order, with their temporaries in %t order
    std::vector<std::string> order;
    std::map<std::string, std::set<long long>> temps;
    std::string cur;
    for (const IRInstruction& in : ir_) {
        if (in.opcode == "FUNC_BEGIN") {
            cur = parse(in.dest).name;
            order.push_back(cur);
        }
        const Operand d = parse(in.dest);
        if (d.kind == "temp") {
            temps[cur].insert(d.num);
        }
    }
    std::map<std::string, int> cursor;
    for (const std::string& f : order) {
        cursor[f] = 0;
    }

    // Parameters at [ebp + 8 + 4i]; locals in SYM_ID order below ebp
    for (SymbolTableEntry& sy : table_.symbols) {
        const auto c = cursor.find(sy.enclosingFunc);
        if (c == cursor.end()) {
            invariant("symbol " + sy.identName + " belongs to function '" + sy.enclosingFunc + "' without IR block");
        }
        if (sy.dataType.compare(0, 7, "struct ") == 0) {
            const auto st = structByName.find(sy.dataType.substr(7));
            if (st == structByName.end()) {
                invariant("symbol " + sy.identName + " has unknown type " + sy.dataType);
            }
            sy.byteSize = st->second->totalSlotBytes;
        } else {
            sy.byteSize = archWidth(sy.dataType);
        }
        if (sy.symKind == "PARAM") {
            int index = -1;
            for (const FunctionInfo& f : table_.functions) {
                if (f.funcName == sy.enclosingFunc) {
                    for (const ParamInfo& p : f.params) {
                        if (p.paramName == sy.identName) {
                            index = p.paramIndex;
                        }
                    }
                }
            }
            if (index < 0) {
                invariant("parameter " + sy.identName + " is not in the signature of " + sy.enclosingFunc);
            }
            sy.ebpOffset = 8 + 4 * index;
        } else {
            c->second -= (sy.byteSize < 4 ? 4 : sy.byteSize);
            sy.ebpOffset = c->second;
        }
        module_.memSyms.push_back(MemSymInfo{sy.symId, sy.identName, sy.enclosingFunc, sy.byteSize, sy.ebpOffset});
    }

    // IR temporaries (always full dwords) after the locals, then the frame size
    for (const std::string& f : order) {
        for (long long t : temps[f]) {
            cursor[f] -= 4;
            tempOffset_[f][t] = cursor[f];
            module_.memTemps.push_back(MemTempInfo{"%t" + std::to_string(t), f, 4, cursor[f]});
        }
        for (FunctionInfo& fi : table_.functions) {
            if (fi.funcName == f) {
                fi.stackFrameBytes = -cursor[f];
            }
        }
        module_.memFuncs.push_back(MemFuncInfo{f, -cursor[f]});
    }
}

// ---------------------------------------------------------------------------
// Operands
// ---------------------------------------------------------------------------

CodeGen1::Operand CodeGen1::parse(const std::string& text) {
    Operand o;
    if (text == "@NONE") {
        o.kind = "none";
        return o;
    }
    if (text.compare(0, 2, "%t") == 0) {
        o.kind = "temp";
        o.num = std::stoll(text.substr(2));
        o.name = text;
        return o;
    }
    const std::size_t c = text.find(':');
    o.kind = text.substr(0, c);
    const std::string rest = text.substr(c + 1);
    if (o.kind == "sym") {
        const std::size_t c2 = rest.find(':');
        o.num = std::stoll(rest.substr(0, c2));
        o.name = rest.substr(c2 + 1);
    } else if (o.kind == "lit" || o.kind == "argc") {
        o.num = std::stoll(rest);
    } else if (o.kind == "field") {
        const std::size_t a = rest.find(':');
        const std::size_t b = rest.find(':', a + 1);
        const std::size_t d = rest.find(':', b + 1);
        o.num = std::stoll(rest.substr(0, a));
        o.num2 = std::stoll(rest.substr(b + 1, d - b - 1));
        o.name = rest.substr(d + 1);
    } else {
        o.name = rest;   // fn:, lbl:
    }
    return o;
}

const SymbolTableEntry& CodeGen1::symbol(const Operand& o) const {
    if (o.kind != "sym" || o.num < 0 || static_cast<std::size_t>(o.num) >= table_.symbols.size()) {
        invariant("operand is not a symbol of .sym Section 4");
    }
    return table_.symbols[static_cast<std::size_t>(o.num)];
}

std::string CodeGen1::displayName(const Operand& o) const {
    if (o.kind == "lit") return std::to_string(o.num);
    return o.name;
}

std::string CodeGen1::symAddress(const Operand& o) const {
    return address(symbol(o).ebpOffset);
}

std::string CodeGen1::tempAddress(const Operand& o) const {
    const auto f = tempOffset_.find(curFunc_);
    if (f == tempOffset_.end() || f->second.count(o.num) == 0) {
        invariant("temporary " + o.name + " has no slot in function " + curFunc_);
    }
    return address(f->second.at(o.num));
}

std::string CodeGen1::fieldAddress(const Operand& var, const Operand& field, std::string& fieldTypeOut,
                                   std::string& fieldTextOut) const {
    const SymbolTableEntry& sy = symbol(var);
    if (field.num < 0 || static_cast<std::size_t>(field.num) >= table_.structs.size()) {
        invariant("field operand names no struct of .sym Section 1");
    }
    const StructInfo& s = table_.structs[static_cast<std::size_t>(field.num)];
    if (field.num2 < 0 || static_cast<std::size_t>(field.num2) >= s.fields.size()) {
        invariant("field operand names no field of struct " + s.structName);
    }
    const FieldInfo& f = s.fields[static_cast<std::size_t>(field.num2)];
    fieldTypeOut = f.fieldType;
    fieldTextOut = sy.identName + "." + f.fieldName;
    return address(sy.ebpOffset + f.slotOffset);
}

// ---------------------------------------------------------------------------
// Record emission
// ---------------------------------------------------------------------------

void CodeGen1::emitDir(const std::string& kind, const std::string& sym, const std::string& comment) {
    AsmRecord r;
    r.recId = static_cast<int>(module_.records.size());
    r.recKind = "DIR";
    r.field1 = kind;
    r.field2 = sym;
    r.field3 = "@NONE";
    r.dataType = "@NONE";
    r.astNodeId = -1;
    r.comment = comment;
    r.nasmText = asm_schema::canonicalText(r);
    module_.records.push_back(r);
}

void CodeGen1::emitLabel(const std::string& name, const std::string& kind, int node, const std::string& comment) {
    AsmRecord r;
    r.recId = static_cast<int>(module_.records.size());
    r.recKind = "LBL";
    r.field1 = name;
    r.field2 = kind;
    r.field3 = curFunc_;
    r.dataType = "@NONE";
    r.astNodeId = node;
    r.comment = comment;
    r.nasmText = asm_schema::canonicalText(r);
    module_.records.push_back(r);
}

void CodeGen1::emitIns(const std::string& op, const std::string& op1, const std::string& op2, const std::string& dt,
                       int node, const std::string& comment) {
    AsmRecord r;
    r.recId = static_cast<int>(module_.records.size());
    r.recKind = "INS";
    r.field1 = op;
    r.field2 = op1;
    r.field3 = op2;
    r.dataType = dt;
    r.astNodeId = node;
    r.comment = comment;
    r.nasmText = asm_schema::canonicalText(r);
    module_.records.push_back(r);
}

// Loads operand o into reg ("eax" or "ecx"), normalized to 32 bits (Section 5.6-A5)
void CodeGen1::load(const std::string& reg, const Operand& o, const std::string& dt, int node,
                    const std::string& comment) {
    if (o.kind == "lit") {
        emitIns("mov", reg, std::to_string(o.num), dt, node, comment);
    } else if (o.kind == "temp") {
        emitIns("mov", reg, "dword " + tempAddress(o), dt, node, comment);
    } else if (o.kind == "sym") {
        const std::string& t = symbol(o).dataType;
        const std::string m = symAddress(o);
        if (t == "int32" || t == "uint32") {
            emitIns("mov", reg, "dword " + m, dt, node, comment);
        } else if (t == "int16") {
            emitIns("movsx", reg, "word " + m, dt, node, comment);
        } else if (t == "uint16") {
            emitIns("movzx", reg, "word " + m, dt, node, comment);
        } else if (t == "char") {
            emitIns("movzx", reg, "byte " + m, dt, node, comment);
        } else {
            invariant("cannot load symbol " + o.name + " of type " + t);
        }
    } else {
        invariant("cannot load operand of kind " + o.kind);
    }
}

// Stores eax into a temporary (dword) or a scalar symbol (by its type)
void CodeGen1::store(const Operand& dest, const std::string& dt, int node, const std::string& comment) {
    if (dest.kind == "temp") {
        emitIns("mov", "dword " + tempAddress(dest), "eax", dt, node, comment);
        return;
    }
    const std::string& t = symbol(dest).dataType;
    const std::string m = symAddress(dest);
    if (t == "int32" || t == "uint32") {
        emitIns("mov", "dword " + m, "eax", dt, node, comment);
    } else if (t == "int16" || t == "uint16") {
        emitIns("mov", "word " + m, "ax", dt, node, comment);
    } else if (t == "char") {
        emitIns("mov", "byte " + m, "al", dt, node, comment);
    } else {
        invariant("cannot store into symbol " + dest.name + " of type " + t);
    }
}

void CodeGen1::epilogue(const std::string& retType, int node) {
    emitIns("mov", "esp", "ebp", "@NONE", node, "restore esp");
    emitIns("pop", "ebp", "@NONE", "@NONE", node, "restore ebp");
    emitIns("ret", "@NONE", "@NONE", retType, node, "return to caller");
}

// ---------------------------------------------------------------------------
// One fixed template per IR instruction (Section 5.6-D)
// ---------------------------------------------------------------------------

void CodeGen1::lowerFunctionBegin(std::size_t index) {
    const IRInstruction& in = ir_[index];
    curFunc_ = parse(in.dest).name;
    curRetType_ = in.dataType;
    const int node = in.astNodeId;
    emitDir("GLOBAL", curFunc_, "export symbol");
    emitLabel(curFunc_, "FUNC_ENTRY", node, "entry label");
    emitIns("push", "ebp", "@NONE", "@NONE", node, "save ebp");
    emitIns("mov", "ebp", "esp", "@NONE", node, "set frame pointer");
    int frame = 0;
    std::vector<std::string> slotNames;
    for (const SymbolTableEntry& sy : table_.symbols) {
        if (sy.enclosingFunc == curFunc_ && sy.symKind != "PARAM") {
            slotNames.push_back(sy.identName);
        }
    }
    for (const MemTempInfo& t : module_.memTemps) {
        if (t.enclosingFunc == curFunc_) {
            slotNames.push_back(t.tempName);
        }
    }
    for (const MemFuncInfo& f : module_.memFuncs) {
        if (f.funcName == curFunc_) {
            frame = f.stackFrameBytes;
        }
    }
    if (frame > 0) {
        emitIns("sub", "esp", std::to_string(frame), "@NONE", node, "allocate " + listNames(slotNames));
    }
}

void CodeGen1::lowerCall(std::size_t index) {
    const IRInstruction& call = ir_[index];
    const Operand fn = parse(call.arg1);
    const long long p = parse(call.arg2).num;
    const int node = call.astNodeId;
    // Arguments right-to-left, each a normalized 4-byte value (Section 5.6-A3)
    for (long long i = p - 1; i >= 0; --i) {
        const IRInstruction& param = ir_[index - static_cast<std::size_t>(p) + static_cast<std::size_t>(i)];
        const std::string dt = asmType(param.dataType);
        const std::string n = std::to_string(i);
        load("eax", parse(param.arg1), dt, param.astNodeId, "load argument " + n + " " + displayName(parse(param.arg1)));
        emitIns("push", "eax", "@NONE", dt, param.astNodeId, "push argument " + n);
    }
    const std::string retType = (call.opcode == "CALL") ? call.dataType : "khali";
    emitIns("call", fn.name, "@NONE", retType, node, "call " + fn.name);
    if (p > 0) {
        emitIns("add", "esp", std::to_string(4 * p), "@NONE", node,
                "remove " + std::to_string(p) + (p == 1 ? " argument" : " arguments"));
    }
    if (call.opcode == "CALL") {
        const Operand dest = parse(call.dest);
        store(dest, retType, node, "store return value in " + dest.name);
    }
}

void CodeGen1::lowerInstruction(std::size_t index) {
    const IRInstruction& in = ir_[index];
    const std::string& op = in.opcode;
    const std::string dt = asmType(in.dataType);
    const int node = in.astNodeId;
    const Operand dest = parse(in.dest);
    const Operand a1 = parse(in.arg1);
    const Operand a2 = parse(in.arg2);

    if (op == "FUNC_BEGIN") {
        lowerFunctionBegin(index);
    } else if (op == "FUNC_END" || op == "PARAM") {
        // FUNC_END: the preceding RET/RET_VOID already emitted the epilogue.
        // PARAM: pushed by the CALL/CALL_VOID that consumes its group.
    } else if (op == "ASSIGN") {
        load("eax", a1, dt, node, "load " + displayName(a1));
        store(dest, dt, node, "store into " + dest.name);
    } else if (op == "ADD" || op == "SUB" || op == "MUL") {
        const char* sign = (op == "ADD") ? "+" : (op == "SUB") ? "-" : "*";
        const std::string mnemonic = (op == "ADD") ? "add" : (op == "SUB") ? "sub" : "imul";
        const std::string expr = displayName(a1) + " " + sign + " " + displayName(a2);
        load("eax", a1, dt, node, "load " + displayName(a1));
        load("ecx", a2, dt, node, "load " + displayName(a2));
        if (is16(in.dataType)) {
            emitIns(mnemonic, "ax", "cx", dt, node, "compute " + expr + " in 16 bits");
            if (isSigned(in.dataType)) {
                emitIns("cwde", "@NONE", "@NONE", dt, node, "sign-extend ax into eax");
            } else {
                emitIns("movzx", "eax", "ax", dt, node, "zero-extend ax into eax");
            }
        } else {
            emitIns(mnemonic, "eax", "ecx", dt, node, "compute " + expr);
        }
        const char* what = (op == "ADD") ? "sum" : (op == "SUB") ? "difference" : "product";
        store(dest, dt, node, std::string("store ") + what + " in " + dest.name);
    } else if (op == "DIV") {
        load("eax", a1, dt, node, "load " + displayName(a1));
        load("ecx", a2, dt, node, "load divisor " + displayName(a2));
        const std::string& t = in.dataType;
        if (t == "int32") {
            emitIns("cdq", "@NONE", "@NONE", dt, node, "sign-extend eax into edx");
            emitIns("idiv", "ecx", "@NONE", dt, node, "signed divide edx:eax by ecx");
        } else if (t == "uint32") {
            emitIns("xor", "edx", "edx", dt, node, "zero upper 32 bits");
            emitIns("div", "ecx", "@NONE", dt, node, "unsigned divide edx:eax by ecx");
        } else if (t == "int16") {
            emitIns("cwd", "@NONE", "@NONE", dt, node, "sign-extend ax into dx");
            emitIns("idiv", "cx", "@NONE", dt, node, "signed divide dx:ax by cx");
            emitIns("cwde", "@NONE", "@NONE", dt, node, "sign-extend quotient ax into eax");
        } else {
            emitIns("xor", "dx", "dx", dt, node, "zero upper 16 bits");
            emitIns("div", "cx", "@NONE", dt, node, "unsigned divide dx:ax by cx");
            emitIns("movzx", "eax", "ax", dt, node, "zero-extend quotient ax into eax");
        }
        store(dest, dt, node, "store quotient in " + dest.name);
    } else if (op.compare(0, 4, "CMP_") == 0) {
        const std::string expr = displayName(a1) + " " + relText(op) + " " + displayName(a2);
        load("eax", a1, dt, node, "load " + displayName(a1));
        load("ecx", a2, dt, node, "load " + displayName(a2));
        emitIns("cmp", "eax", "ecx", dt, node, "compare " + displayName(a1) + " with " + displayName(a2));
        emitIns(setcc(op, in.dataType), "al", "@NONE", dt, node, "set al if " + expr);
        emitIns("movzx", "eax", "al", dt, node, "widen the flag to eax");
        store(dest, dt, node, "store comparison result in " + dest.name);
    } else if (op == "LABEL") {
        emitLabel(dest.name, "BRANCH_TARGET", node, "branch target");
    } else if (op == "JMP") {
        emitIns("jmp", dest.name, "@NONE", "@NONE", node, "jump to " + dest.name);
    } else if (op == "JMP_FALSE") {
        load("eax", a1, dt, node, "load condition " + displayName(a1));
        emitIns("cmp", "eax", "0", dt, node, "test condition");
        emitIns("je", dest.name, "@NONE", dt, node, "jump to " + dest.name + " if false");
    } else if (op == "FIELD_LOAD") {
        std::string fieldType;
        std::string text;
        const std::string m = fieldAddress(a1, a2, fieldType, text);
        if (fieldType == "int32" || fieldType == "uint32") {
            emitIns("mov", "eax", "dword " + m, dt, node, "load field " + text);
        } else if (fieldType == "int16") {
            emitIns("movsx", "eax", "word " + m, dt, node, "load field " + text);
        } else if (fieldType == "uint16") {
            emitIns("movzx", "eax", "word " + m, dt, node, "load field " + text);
        } else {
            emitIns("movzx", "eax", "byte " + m, dt, node, "load field " + text);
        }
        store(dest, dt, node, "store field value in " + dest.name);
    } else if (op == "FIELD_STORE") {
        std::string fieldType;
        std::string text;
        const std::string m = fieldAddress(dest, a1, fieldType, text);
        load("eax", a2, dt, node, "load " + displayName(a2));
        if (fieldType == "int32" || fieldType == "uint32") {
            emitIns("mov", "dword " + m, "eax", dt, node, "store into field " + text);
        } else if (fieldType == "int16" || fieldType == "uint16") {
            emitIns("mov", "word " + m, "ax", dt, node, "store into field " + text);
        } else {
            emitIns("mov", "byte " + m, "al", dt, node, "store into field " + text);
        }
    } else if (op == "CALL" || op == "CALL_VOID") {
        lowerCall(index);
    } else if (op == "RET") {
        if (a1.kind == "lit") {
            load("eax", a1, dt, node, "return literal " + displayName(a1));
        } else {
            load("eax", a1, dt, node, "load return value " + displayName(a1));
        }
        epilogue(dt, node);
    } else if (op == "RET_VOID") {
        epilogue("khali", node);
    } else {
        invariant("unknown IR opcode " + op);
    }
}
