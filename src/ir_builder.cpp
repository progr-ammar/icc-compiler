#include "ir_builder.h"

#include <cstddef>
#include <exception>
#include <sstream>

#include "ast_reader.h"
#include "ir_schema.h"
#include "ir_writer.h"
#include "sym_reader.h"

// Lowering rules (Section 5.5 "Lowering Conventions"; resolutions of the points
// Section 5.5 leaves open are recorded in doc/IMPLEMENTATION_STATUS.md):
//
//   * Expressions are evaluated left-to-right into fresh temporaries; leaves are
//     operands: VAR_REF -> sym:<id>:<name>, and every node Phase 3 annotated as a
//     constant expression (INT_LIT, CHAR_LIT, pure INT_LITERAL BIN_EXPR) ->
//     lit:<FOLDED_CONST_VAL>.
//   * Labels: one per-file counter n (from 1) shared by agar and jabtak, taken
//     when the statement is entered, so outer statements number before inner ones.
//   * AST_NODE_ID: FUNC_BEGIN/FUNC_END -> FUNC_DEF; arithmetic -> BIN_EXPR;
//     CMP_* -> REL_EXPR; FIELD_LOAD -> FIELD_ACCESS; ASSIGN/FIELD_STORE ->
//     ASSIGN_STMT; JMP_FALSE/JMP/LABEL -> IF_STMT or WHILE_STMT; PARAM/CALL/
//     CALL_VOID -> FUNC_CALL_EXPR or CALL_STMT; RET/RET_VOID -> RETURN_STMT.
//   * COMMENT texts reproduce the Section 5.5 golden files (see emit sites).

namespace {

struct BuildError {
    std::string code;
    std::string detail;
};

[[noreturn]] void invariant(const std::string& detail) {
    throw BuildError{"FATAL_IO_INVARIANT_VIOLATION", detail};
}

std::string quote(const std::string& s) {
    return "'" + s + "'";
}

int precedence(const std::string& op) {
    return (op == "*" || op == "/") ? 2 : 1;
}

std::string arithOpcode(const std::string& op) {
    if (op == "+") return "ADD";
    if (op == "-") return "SUB";
    if (op == "*") return "MUL";
    if (op == "/") return "DIV";
    invariant("BIN_EXPR has unknown operator " + quote(op));
}

std::string compareOpcode(const std::string& op) {
    if (op == "<") return "CMP_LT";
    if (op == ">") return "CMP_GT";
    if (op == "=") return "CMP_EQ";
    if (op == "!=") return "CMP_NE";
    if (op == "<=") return "CMP_LE";
    if (op == ">=") return "CMP_GE";
    invariant("REL_EXPR has unknown operator " + quote(op));
}

} // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

bool IrBuilder::build(const std::string& inputAstPath, const std::string& inputSymPath) {
    reset();
    AstReader astReader;
    if (!astReader.read(inputAstPath)) {
        return fail(astReader.getErrorCode(), astReader.getErrorMessage(), false);
    }
    SymReader symReader;
    if (!symReader.read(inputSymPath, static_cast<int>(astReader.getAstNodes().size()))) {
        return fail(symReader.getErrorCode(), symReader.getErrorMessage(), false);
    }
    nodes_ = astReader.getAstNodes();
    table_ = symReader.getSymbolTable();
    sourceFilename_ = astReader.getSourceFilename();
    if (symReader.getSourceFilename() != sourceFilename_) {
        return fail("FATAL_IO_INVARIANT_VIOLATION", ".sym @SOURCE " + quote(symReader.getSourceFilename()) +
                                                    " does not match .ast @SOURCE " + quote(sourceFilename_));
    }

    try {
        const ASTNode& root = node(0);
        if (root.nodeKind != "PROG") {
            invariant("AST node 0 is not PROG");
        }
        for (int c : root.childIds) {
            if (node(c).nodeKind == "FUNC_DEF") {
                lowerFunction(c);
            }
        }
        if (instrs_.empty()) {
            invariant("the module defines no function to lower");
        }
        // Self-check against the shared .ir rules before declaring success
        ir_schema::Context ctx;
        ctx.symbols = &table_;
        ctx.totalAstNodes = static_cast<int>(nodes_.size());
        ir_schema::Violation v;
        if (!ir_schema::validateProgram(instrs_, "ICC_IR", ctx, v)) {
            invariant("internal error: built IR violates the .ir schema at instruction " +
                      std::to_string(v.index) + ": " + v.message);
        }
    } catch (const BuildError& e) {
        return fail(e.code, e.detail);
    } catch (const std::exception& ex) {
        return fail("", std::string("Unexpected runtime exception during IR building: ") + ex.what());
    }
    built_ = true;
    return true;
}

bool IrBuilder::writeIr(const std::string& outputIrPath) {
    if (!built_) {
        hasError_ = true;
        errorCode_.clear();
        errorMessage_ = "writeIr() requires a preceding successful build()";
        return false;
    }
    ir_schema::Context ctx;
    ctx.symbols = &table_;
    ctx.totalAstNodes = static_cast<int>(nodes_.size());
    IrWriter writer;
    if (!writer.write(outputIrPath, "ICC_IR", sourceFilename_, instrs_, ctx)) {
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

const std::vector<IRInstruction>& IrBuilder::getInstructions() const { return instrs_; }
const std::string& IrBuilder::getSourceFilename() const { return sourceFilename_; }
bool IrBuilder::hasError() const { return hasError_; }
const std::string& IrBuilder::getErrorCode() const { return errorCode_; }
const std::string& IrBuilder::getErrorMessage() const { return errorMessage_; }

// ---------------------------------------------------------------------------
// State and diagnostics
// ---------------------------------------------------------------------------

void IrBuilder::reset() {
    nodes_.clear();
    table_ = SymbolTable();
    sourceFilename_.clear();
    built_ = false;
    instrs_.clear();
    labelCounter_ = 0;
    tempCounter_ = 0;
    curFuncName_.clear();
    curRetType_.clear();
    readSymbols_.clear();
    hasError_ = false;
    errorCode_.clear();
    errorMessage_.clear();
}

bool IrBuilder::fail(const std::string& code, const std::string& detail, bool decorate) {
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
// Checked access to the reconstructed .ast / .sym
// ---------------------------------------------------------------------------

const ASTNode& IrBuilder::node(int id) const {
    if (id < 0 || static_cast<std::size_t>(id) >= nodes_.size()) {
        invariant("AST node " + std::to_string(id) + " does not exist");
    }
    return nodes_[static_cast<std::size_t>(id)];
}

const NodeTypeAnnotation& IrBuilder::ann(int id) const {
    if (id < 0 || static_cast<std::size_t>(id) >= table_.nodeTypes.size()) {
        invariant("AST node " + std::to_string(id) + " has no @NODE_TYPE annotation");
    }
    return table_.nodeTypes[static_cast<std::size_t>(id)];
}

const ASTNode& IrBuilder::child(int id, std::size_t index) const {
    const ASTNode& n = node(id);
    if (index >= n.childIds.size()) {
        invariant(n.nodeKind + " node " + std::to_string(id) + " has no child " + std::to_string(index));
    }
    return node(n.childIds[index]);
}

const FunctionInfo& IrBuilder::functionNamed(const std::string& name, int atNode) const {
    for (const FunctionInfo& f : table_.functions) {
        if (f.funcName == name) {
            return f;
        }
    }
    invariant("function " + quote(name) + " (AST node " + std::to_string(atNode) + ") is not in .sym Section 2");
}

const SymbolTableEntry& IrBuilder::symbolOf(int varRefNode) const {
    const ASTNode& n = node(varRefNode);
    const NodeTypeAnnotation& a = ann(varRefNode);
    if (n.nodeKind != "VAR_REF" || a.refKind != "LOCAL_SYM" || a.resolvedId < 0 ||
        static_cast<std::size_t>(a.resolvedId) >= table_.symbols.size()) {
        invariant("AST node " + std::to_string(varRefNode) + " is not a VAR_REF resolved to a .sym symbol");
    }
    const SymbolTableEntry& sy = table_.symbols[static_cast<std::size_t>(a.resolvedId)];
    if (sy.identName != n.lexeme || sy.enclosingFunc != curFuncName_) {
        invariant("VAR_REF " + quote(n.lexeme) + " (AST node " + std::to_string(varRefNode) +
                  ") does not match symbol " + std::to_string(sy.symId) + " " + quote(sy.identName) +
                  " of function " + quote(sy.enclosingFunc));
    }
    return sy;
}

// field:<STRUCT_ID>:<structName>:<FIELD_INDEX>:<fieldName> for a FIELD_ACCESS node
std::string IrBuilder::fieldOperand(int fa, std::string& baseSymOut, std::string& fieldTypeOut) const {
    const ASTNode& n = node(fa);
    const NodeTypeAnnotation& a = ann(fa);
    if (n.nodeKind != "FIELD_ACCESS" || a.refKind != "FIELD_ACCESS_REF") {
        invariant("AST node " + std::to_string(fa) + " is not an annotated FIELD_ACCESS");
    }
    const SymbolTableEntry& sy = symbolOf(n.childIds.empty() ? -1 : n.childIds[0]);
    if (sy.symId != a.resolvedId || sy.dataType.compare(0, 7, "struct ") != 0) {
        invariant("FIELD_ACCESS node " + std::to_string(fa) + " does not resolve to its struct variable");
    }
    const std::string structName = sy.dataType.substr(7);
    for (const StructInfo& s : table_.structs) {
        if (s.structName != structName) {
            continue;
        }
        if (a.resolvedSubId < 0 || static_cast<std::size_t>(a.resolvedSubId) >= s.fields.size() ||
            s.fields[static_cast<std::size_t>(a.resolvedSubId)].fieldName != n.lexeme) {
            invariant("FIELD_ACCESS node " + std::to_string(fa) + " names no field " + quote(n.lexeme) +
                      " of struct " + quote(structName));
        }
        const FieldInfo& f = s.fields[static_cast<std::size_t>(a.resolvedSubId)];
        baseSymOut = "sym:" + std::to_string(sy.symId) + ":" + sy.identName;
        fieldTypeOut = f.fieldType;
        return "field:" + std::to_string(s.structId) + ":" + s.structName + ":" + std::to_string(f.fieldIndex) +
               ":" + f.fieldName;
    }
    invariant("struct " + quote(structName) + " is not in .sym Section 1");
}

// ---------------------------------------------------------------------------
// Emission helpers
// ---------------------------------------------------------------------------

void IrBuilder::emit(const std::string& opcode, const std::string& dataType, const std::string& dest,
                     const std::string& arg1, const std::string& arg2, int astNodeId, const std::string& comment) {
    IRInstruction in;
    in.irId = static_cast<int>(instrs_.size());
    in.opcode = opcode;
    in.dataType = dataType;
    in.dest = dest;
    in.arg1 = arg1;
    in.arg2 = arg2;
    in.astNodeId = astNodeId;
    in.comment = comment;
    instrs_.push_back(in);
}

std::string IrBuilder::newTemp() {
    return "%t" + std::to_string(tempCounter_++);
}

std::string IrBuilder::newLabelSuffix() {
    return std::to_string(++labelCounter_);
}

// ---------------------------------------------------------------------------
// Functions, blocks and statements
// ---------------------------------------------------------------------------

// Every symbol that is read (a VAR_REF that is not the target of an assignment)
void IrBuilder::collectReads(int id) {
    const ASTNode& n = node(id);
    if (n.nodeKind == "VAR_REF") {
        const ASTNode& parent = node(n.parentId);
        if (!(parent.nodeKind == "ASSIGN_STMT" && n.childIndex == 0)) {
            readSymbols_.insert(ann(id).resolvedId);
        }
    }
    for (int c : n.childIds) {
        collectReads(c);
    }
}

void IrBuilder::lowerFunction(int fd) {
    const ASTNode& n = node(fd);
    const FunctionInfo& f = functionNamed(n.lexeme, fd);
    if (f.isExternal || f.returnType != n.astOp) {
        invariant("FUNC_DEF " + quote(n.lexeme) + " does not match a local .sym Section 2 definition");
    }
    curFuncName_ = f.funcName;
    curRetType_ = f.returnType;
    tempCounter_ = 0;
    readSymbols_.clear();
    collectReads(fd);

    const std::string fn = "fn:" + f.funcName;
    emit("FUNC_BEGIN", f.returnType, fn, "@NONE", "@NONE", fd, "fn " + f.returnType + " " + f.funcName);
    if (n.childIds.empty()) {
        invariant("FUNC_DEF " + quote(n.lexeme) + " has no body");
    }
    lowerBlock(n.childIds.back());
    emit("FUNC_END", f.returnType, fn, "@NONE", "@NONE", fd, "end fn " + f.funcName);
}

void IrBuilder::lowerBlock(int block) {
    if (node(block).nodeKind != "BLOCK_CST") {
        invariant("AST node " + std::to_string(block) + " is not a BLOCK_CST");
    }
    // DECL_LIST (child 0) emits nothing: all locals of a function share one frame.
    const ASTNode& stmts = child(block, 1);
    for (int s : stmts.childIds) {
        lowerStatement(s);
    }
}

void IrBuilder::lowerStatement(int s) {
    const std::string& k = node(s).nodeKind;
    if (k == "ASSIGN_STMT") {
        lowerAssign(s);
    } else if (k == "IF_STMT") {
        lowerIf(s);
    } else if (k == "WHILE_STMT") {
        lowerWhile(s);
    } else if (k == "RETURN_STMT") {
        lowerReturn(s);
    } else if (k == "CALL_STMT") {
        lowerCall(s, true);
    } else if (k == "BLOCK_CST") {
        lowerBlock(s);   // standalone shro ... khtm: no instructions of its own
    } else {
        invariant("AST node " + std::to_string(s) + " (" + k + ") is not a statement");
    }
}

void IrBuilder::lowerAssign(int as) {
    if (node(as).childIds.size() != 2) {
        invariant("ASSIGN_STMT node " + std::to_string(as) + " does not have 2 children");
    }
    const ASTNode& target = child(as, 0);
    const int valueNode = node(as).childIds[1];
    const std::string value = lowerExpr(valueNode);
    const std::string text = render(target.nodeId) + " medalo " + render(valueNode);

    if (target.nodeKind == "VAR_REF") {
        const SymbolTableEntry& sy = symbolOf(target.nodeId);
        const std::string comment =
            readSymbols_.count(sy.symId) != 0 ? text : "dead store to " + sy.identName;
        emit("ASSIGN", sy.dataType, "sym:" + std::to_string(sy.symId) + ":" + sy.identName, value, "@NONE", as,
             comment);
    } else if (target.nodeKind == "FIELD_ACCESS") {
        std::string base;
        std::string fieldType;
        const std::string field = fieldOperand(target.nodeId, base, fieldType);
        emit("FIELD_STORE", fieldType, base, field, value, as, text);
    } else {
        invariant("ASSIGN_STMT node " + std::to_string(as) + " has a target of kind " + target.nodeKind);
    }
}

void IrBuilder::lowerIf(int is) {
    const ASTNode& n = node(is);
    if (n.childIds.size() != 2 && n.childIds.size() != 3) {
        invariant("IF_STMT node " + std::to_string(is) + " has " + std::to_string(n.childIds.size()) + " children");
    }
    const std::string k = newLabelSuffix();
    const std::string endLbl = "lbl:L_ENDIF_" + k;
    std::string dt;
    const std::string cond = lowerCondition(n.childIds[0], dt);
    if (n.childIds.size() == 2) {
        emit("JMP_FALSE", dt, endLbl, cond, "@NONE", is, "jump if " + cond + " is false");
        lowerBlock(n.childIds[1]);
    } else {
        const std::string elseLbl = "lbl:L_ELSE_" + k;
        emit("JMP_FALSE", dt, elseLbl, cond, "@NONE", is, "jump if " + cond + " is false");
        lowerBlock(n.childIds[1]);
        emit("JMP", "@NONE", endLbl, "@NONE", "@NONE", is, "skip magar block");
        emit("LABEL", "@NONE", elseLbl, "@NONE", "@NONE", is, "begin magar block");
        lowerBlock(n.childIds[2]);
    }
    emit("LABEL", "@NONE", endLbl, "@NONE", "@NONE", is, "end agar block");
}

void IrBuilder::lowerWhile(int ws) {
    const ASTNode& n = node(ws);
    if (n.childIds.size() != 2) {
        invariant("WHILE_STMT node " + std::to_string(ws) + " does not have 2 children");
    }
    const std::string k = newLabelSuffix();
    const std::string headLbl = "lbl:L_WHILE_" + k;
    const std::string endLbl = "lbl:L_ENDWHILE_" + k;
    emit("LABEL", "@NONE", headLbl, "@NONE", "@NONE", ws, "begin jabtak loop");
    std::string dt;
    const std::string cond = lowerCondition(n.childIds[0], dt);
    emit("JMP_FALSE", dt, endLbl, cond, "@NONE", ws, "jump if " + cond + " is false");
    lowerBlock(n.childIds[1]);
    emit("JMP", "@NONE", headLbl, "@NONE", "@NONE", ws, "repeat jabtak loop");
    emit("LABEL", "@NONE", endLbl, "@NONE", "@NONE", ws, "end jabtak loop");
}

void IrBuilder::lowerReturn(int rs) {
    const ASTNode& payload = child(rs, 0);
    if (payload.nodeKind == "VOID_KHALI") {
        if (curRetType_ != "khali") {
            invariant("wapis khali in function " + quote(curFuncName_) + " returning " + curRetType_);
        }
        emit("RET_VOID", "khali", "@NONE", "@NONE", "@NONE", rs, "wapis khali");
        return;
    }
    if (curRetType_ == "khali") {
        invariant("wapis with a value in khali function " + quote(curFuncName_));
    }
    const std::string value = lowerExpr(payload.nodeId);
    emit("RET", curRetType_, "@NONE", value, "@NONE", rs, "wapis " + render(payload.nodeId));
}

// FUNC_CALL_EXPR or CALL_STMT. Every argument is evaluated before the first PARAM
// of this call; returns the result temporary ("@NONE" for a khali callee).
std::string IrBuilder::lowerCall(int call, bool asStatement) {
    const ASTNode& n = node(call);
    const FunctionInfo& f = functionNamed(n.lexeme, call);
    if (f.params.size() != n.childIds.size()) {
        invariant("call to " + quote(f.funcName) + " (AST node " + std::to_string(call) + ") passes " +
                  std::to_string(n.childIds.size()) + " argument(s) for " + std::to_string(f.params.size()) +
                  " parameter(s)");
    }
    std::vector<std::string> args;
    for (int a : n.childIds) {
        args.push_back(lowerExpr(a));
    }
    for (std::size_t i = 0; i < args.size(); ++i) {
        emit("PARAM", f.params[i].paramType, "@NONE", args[i], "argc:" + std::to_string(i), call,
             "argument " + std::to_string(i) + " of " + f.funcName);
    }
    const std::string fn = "fn:" + f.funcName;
    const std::string argc = "argc:" + std::to_string(args.size());
    if (f.returnType == "khali") {
        if (!asStatement) {
            invariant("khali function " + quote(f.funcName) + " is called as an expression");
        }
        emit("CALL_VOID", "khali", "@NONE", fn, argc, call, render(call));
        return "@NONE";
    }
    const std::string t = newTemp();
    emit("CALL", f.returnType, t, fn, argc, call, render(call) + (asStatement ? " (result unused)" : ""));
    return t;
}

// COND -> EX REL_OP EX goes through CMP_* into a BOOL_COND temporary;
// COND -> EX passes the integer value itself (DATA_TYPE = its integer type).
std::string IrBuilder::lowerCondition(int c, std::string& dataTypeOut) {
    const ASTNode& n = node(c);
    if (n.nodeKind == "REL_EXPR") {
        if (n.childIds.size() != 2) {
            invariant("REL_EXPR node " + std::to_string(c) + " does not have 2 children");
        }
        const std::string lhs = lowerExpr(n.childIds[0]);
        const std::string rhs = lowerExpr(n.childIds[1]);
        const std::string& operandType = ann(n.childIds[0]).evaluatedType;
        if (operandType != ann(n.childIds[1]).evaluatedType) {
            invariant("REL_EXPR node " + std::to_string(c) + " compares operands of different types");
        }
        const std::string t = newTemp();
        emit(compareOpcode(n.astOp), operandType, t, lhs, rhs, c,
             render(c) + " (operands " + operandType + ", result BOOL_COND)");
        dataTypeOut = "BOOL_COND";
        return t;
    }
    dataTypeOut = ann(c).evaluatedType;
    return lowerExpr(c);
}

std::string IrBuilder::lowerExpr(int e) {
    const ASTNode& n = node(e);
    const NodeTypeAnnotation& a = ann(e);
    if (a.isConstExpr) {
        return "lit:" + std::to_string(a.foldedConstVal);
    }
    const std::string& k = n.nodeKind;
    if (k == "VAR_REF") {
        const SymbolTableEntry& sy = symbolOf(e);
        return "sym:" + std::to_string(sy.symId) + ":" + sy.identName;
    }
    if (k == "INT_LIT" || k == "CHAR_LIT") {
        invariant(k + " node " + std::to_string(e) + " is not annotated as a constant expression");
    }
    if (k == "FIELD_ACCESS") {
        std::string base;
        std::string fieldType;
        const std::string field = fieldOperand(e, base, fieldType);
        const std::string t = newTemp();
        emit("FIELD_LOAD", fieldType, t, base, field, e, render(e));
        return t;
    }
    if (k == "FUNC_CALL_EXPR") {
        return lowerCall(e, false);
    }
    if (k == "BIN_EXPR") {
        if (n.childIds.size() != 2) {
            invariant("BIN_EXPR node " + std::to_string(e) + " does not have 2 children");
        }
        const std::string lhs = lowerExpr(n.childIds[0]);
        const std::string rhs = lowerExpr(n.childIds[1]);
        const std::string t = newTemp();
        emit(arithOpcode(n.astOp), a.evaluatedType, t, lhs, rhs, e, render(e));
        return t;
    }
    invariant("AST node " + std::to_string(e) + " (" + k + ") is not an expression");
}

// Source-like text of an expression for COMMENT fields: tokens separated by single
// spaces as in the Citu sources, field access as 'v.f', parentheses only where
// the tree shape needs them.
std::string IrBuilder::render(int e) const {
    const ASTNode& n = node(e);
    const std::string& k = n.nodeKind;
    if (k == "VAR_REF" || k == "INT_LIT" || k == "CHAR_LIT") {
        return n.lexeme;
    }
    if (k == "FIELD_ACCESS") {
        return child(e, 0).lexeme + "." + n.lexeme;
    }
    if (k == "FUNC_CALL_EXPR" || k == "CALL_STMT") {
        std::string s = n.lexeme + " (";
        for (std::size_t i = 0; i < n.childIds.size(); ++i) {
            s += (i == 0 ? " " : " , ") + render(n.childIds[i]);
        }
        return s + " )";
    }
    if (k == "BIN_EXPR" || k == "REL_EXPR") {
        const ASTNode& l = child(e, 0);
        const ASTNode& r = child(e, 1);
        std::string ls = render(l.nodeId);
        std::string rs = render(r.nodeId);
        if (k == "BIN_EXPR") {
            const int p = precedence(n.astOp);
            if (l.nodeKind == "BIN_EXPR" && precedence(l.astOp) < p) {
                ls = "( " + ls + " )";
            }
            if (r.nodeKind == "BIN_EXPR" && precedence(r.astOp) <= p) {
                rs = "( " + rs + " )";
            }
        }
        return ls + " " + n.astOp + " " + rs;
    }
    return n.lexeme;
}
