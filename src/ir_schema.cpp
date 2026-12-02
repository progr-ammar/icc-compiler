#include "ir_schema.h"

#include <cstddef>
#include <limits>
#include <map>
#include <set>

#include "sym_schema.h"

namespace ir_schema {

namespace {

// ---------------------------------------------------------------------------
// Operand grammar (Section 5.5 "Operand conventions")
//   sym:<SYM_ID>:<identName>   %t<K>   lit:<value>   fn:<name>   lbl:<name>
//   field:<STRUCT_ID>:<structName>:<FIELD_INDEX>:<fieldName>   argc:<n>   @NONE
// ---------------------------------------------------------------------------
enum class Kind { None, Sym, Temp, Lit, Field, Fn, Lbl, Argc, Invalid };

struct Operand {
    Kind kind = Kind::Invalid;
    long long num = -1;      // SYM_ID, K, literal value, STRUCT_ID or argc
    long long num2 = -1;     // FIELD_INDEX
    std::string name;        // identName, function, label or struct name
    std::string name2;       // field name
};

bool isIdentifier(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    const char f = s[0];
    if (!((f >= 'a' && f <= 'z') || (f >= 'A' && f <= 'Z') || f == '_')) {
        return false;
    }
    for (char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool isLabelName(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    for (char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

// Canonical non-negative decimal (no sign, no leading zeros) that fits in int
bool parseIndex(const std::string& s, long long& out) {
    if (s.empty() || s.size() > 10 || (s.size() > 1 && s[0] == '0')) {
        return false;
    }
    long long v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + (c - '0');
    }
    if (v > std::numeric_limits<int>::max()) {
        return false;
    }
    out = v;
    return true;
}

// Literal value: -?[0-9]+ within the 64-bit signed range
bool parseLiteral(const std::string& s, long long& out) {
    std::size_t i = 0;
    const bool neg = !s.empty() && s[0] == '-';
    if (neg) {
        i = 1;
    }
    if (i >= s.size()) {
        return false;
    }
    const unsigned long long limit = neg ? 9223372036854775808ULL : 9223372036854775807ULL;
    unsigned long long acc = 0;
    for (; i < s.size(); ++i) {
        const char c = s[i];
        if (c < '0' || c > '9') {
            return false;
        }
        const unsigned long long d = static_cast<unsigned long long>(c - '0');
        if (acc > (limit - d) / 10ULL) {
            return false;
        }
        acc = acc * 10ULL + d;
    }
    if (!neg) {
        out = static_cast<long long>(acc);
    } else if (acc == 9223372036854775808ULL) {
        out = std::numeric_limits<long long>::min();
    } else {
        out = -static_cast<long long>(acc);
    }
    return true;
}

bool startsWith(const std::string& s, const char* p) {
    const std::string prefix(p);
    return s.compare(0, prefix.size(), prefix) == 0;
}

Operand parseOperand(const std::string& s) {
    Operand o;
    if (s == "@NONE") {
        o.kind = Kind::None;
        return o;
    }
    if (startsWith(s, "%t")) {
        if (parseIndex(s.substr(2), o.num)) {
            o.kind = Kind::Temp;
        }
        return o;
    }
    const std::size_t colon = s.find(':');
    if (colon == std::string::npos) {
        return o;
    }
    const std::string prefix = s.substr(0, colon);
    const std::string rest = s.substr(colon + 1);
    if (prefix == "lit") {
        if (parseLiteral(rest, o.num)) {
            o.kind = Kind::Lit;
        }
    } else if (prefix == "fn") {
        if (isIdentifier(rest)) {
            o.kind = Kind::Fn;
            o.name = rest;
        }
    } else if (prefix == "lbl") {
        if (isLabelName(rest)) {
            o.kind = Kind::Lbl;
            o.name = rest;
        }
    } else if (prefix == "argc") {
        if (parseIndex(rest, o.num)) {
            o.kind = Kind::Argc;
        }
    } else if (prefix == "sym") {
        const std::size_t c2 = rest.find(':');
        if (c2 != std::string::npos && parseIndex(rest.substr(0, c2), o.num) && isIdentifier(rest.substr(c2 + 1))) {
            o.kind = Kind::Sym;
            o.name = rest.substr(c2 + 1);
        }
    } else if (prefix == "field") {
        // <STRUCT_ID>:<structName>:<FIELD_INDEX>:<fieldName>
        const std::size_t a = rest.find(':');
        const std::size_t b = (a == std::string::npos) ? a : rest.find(':', a + 1);
        const std::size_t c = (b == std::string::npos) ? b : rest.find(':', b + 1);
        if (c != std::string::npos && rest.find(':', c + 1) == std::string::npos &&
            parseIndex(rest.substr(0, a), o.num) && isIdentifier(rest.substr(a + 1, b - a - 1)) &&
            parseIndex(rest.substr(b + 1, c - b - 1), o.num2) && isIdentifier(rest.substr(c + 1))) {
            o.kind = Kind::Field;
            o.name = rest.substr(a + 1, b - a - 1);
            o.name2 = rest.substr(c + 1);
        }
    }
    return o;
}

bool isValue(const Operand& o) {
    return o.kind == Kind::Sym || o.kind == Kind::Temp || o.kind == Kind::Lit;
}

bool isIntegerType(const std::string& t) {
    return t == "int16" || t == "int32" || t == "uint16" || t == "uint32";
}

bool isPrimitive(const std::string& t) {
    return isIntegerType(t) || t == "char";
}

// ---------------------------------------------------------------------------
// The 23-opcode table (Section 5.5): DATA_TYPE domain and operand kinds
// ---------------------------------------------------------------------------
enum class Dt { RetType, Prim, IntOnly, None, CondType, Khali };
enum class Slot { None, Fn, SymOrTemp, Value, Temp, Lbl, Sym, Field, Argc };

struct OpSpec {
    Dt dt;
    Slot dest;
    Slot arg1;
    Slot arg2;
};

const std::map<std::string, OpSpec>& opcodeTable() {
    static const std::map<std::string, OpSpec> kTable = {
        {"FUNC_BEGIN",  {Dt::RetType,  Slot::Fn,        Slot::None,  Slot::None}},
        {"FUNC_END",    {Dt::RetType,  Slot::Fn,        Slot::None,  Slot::None}},
        {"ASSIGN",      {Dt::Prim,     Slot::SymOrTemp, Slot::Value, Slot::None}},
        {"ADD",         {Dt::IntOnly,  Slot::Temp,      Slot::Value, Slot::Value}},
        {"SUB",         {Dt::IntOnly,  Slot::Temp,      Slot::Value, Slot::Value}},
        {"MUL",         {Dt::IntOnly,  Slot::Temp,      Slot::Value, Slot::Value}},
        {"DIV",         {Dt::IntOnly,  Slot::Temp,      Slot::Value, Slot::Value}},
        {"CMP_LT",      {Dt::Prim,     Slot::Temp,      Slot::Value, Slot::Value}},
        {"CMP_GT",      {Dt::Prim,     Slot::Temp,      Slot::Value, Slot::Value}},
        {"CMP_EQ",      {Dt::Prim,     Slot::Temp,      Slot::Value, Slot::Value}},
        {"CMP_NE",      {Dt::Prim,     Slot::Temp,      Slot::Value, Slot::Value}},
        {"CMP_LE",      {Dt::Prim,     Slot::Temp,      Slot::Value, Slot::Value}},
        {"CMP_GE",      {Dt::Prim,     Slot::Temp,      Slot::Value, Slot::Value}},
        {"LABEL",       {Dt::None,     Slot::Lbl,       Slot::None,  Slot::None}},
        {"JMP",         {Dt::None,     Slot::Lbl,       Slot::None,  Slot::None}},
        {"JMP_FALSE",   {Dt::CondType, Slot::Lbl,       Slot::Value, Slot::None}},
        {"FIELD_LOAD",  {Dt::Prim,     Slot::Temp,      Slot::Sym,   Slot::Field}},
        {"FIELD_STORE", {Dt::Prim,     Slot::Sym,       Slot::Field, Slot::Value}},
        {"PARAM",       {Dt::Prim,     Slot::None,      Slot::Value, Slot::Argc}},
        {"CALL",        {Dt::Prim,     Slot::Temp,      Slot::Fn,    Slot::Argc}},
        {"CALL_VOID",   {Dt::Khali,    Slot::None,      Slot::Fn,    Slot::Argc}},
        {"RET",         {Dt::Prim,     Slot::None,      Slot::Value, Slot::None}},
        {"RET_VOID",    {Dt::Khali,    Slot::None,      Slot::None,  Slot::None}}
    };
    return kTable;
}

bool dtMatches(Dt dt, const std::string& t) {
    switch (dt) {
        case Dt::RetType:  return isPrimitive(t) || t == "khali";
        case Dt::Prim:     return isPrimitive(t);
        case Dt::IntOnly:  return isIntegerType(t);
        case Dt::None:     return t == "@NONE";
        case Dt::CondType: return t == "BOOL_COND" || isIntegerType(t);
        case Dt::Khali:    return t == "khali";
    }
    return false;
}

bool slotMatches(Slot s, const Operand& o) {
    switch (s) {
        case Slot::None:      return o.kind == Kind::None;
        case Slot::Fn:        return o.kind == Kind::Fn;
        case Slot::SymOrTemp: return o.kind == Kind::Sym || o.kind == Kind::Temp;
        case Slot::Value:     return isValue(o);
        case Slot::Temp:      return o.kind == Kind::Temp;
        case Slot::Lbl:       return o.kind == Kind::Lbl;
        case Slot::Sym:       return o.kind == Kind::Sym;
        case Slot::Field:     return o.kind == Kind::Field;
        case Slot::Argc:      return o.kind == Kind::Argc;
    }
    return false;
}

const char* slotName(Slot s) {
    switch (s) {
        case Slot::None:      return "@NONE";
        case Slot::Fn:        return "fn:<name>";
        case Slot::SymOrTemp: return "sym:<id>:<name> or %t<K>";
        case Slot::Value:     return "sym:, %t or lit: operand";
        case Slot::Temp:      return "%t<K>";
        case Slot::Lbl:       return "lbl:<name>";
        case Slot::Sym:       return "sym:<id>:<name>";
        case Slot::Field:     return "field:<sId>:<s>:<fIdx>:<f>";
        case Slot::Argc:      return "argc:<n>";
    }
    return "?";
}

bool fail(Violation& out, int index, const std::string& msg) {
    out.index = index;
    out.message = msg;
    return false;
}

} // namespace

bool isValidTag(const std::string& tag) {
    return tag == "ICC_IR" || tag == "ICC_OPT1_IR";
}

bool validateProgram(const std::vector<IRInstruction>& prog,
                     const std::string& tag,
                     const Context& ctx,
                     Violation& out) {
    out = Violation();
    if (!isValidTag(tag)) {
        return fail(out, -1, "format tag '" + tag + "' is not ICC_IR or ICC_OPT1_IR");
    }
    if (prog.empty()) {
        return fail(out, -1, "an IR module must contain at least one FUNC_BEGIN ... FUNC_END block");
    }
    const bool gapsAllowed = (tag == "ICC_OPT1_IR");
    const SymbolTable* st = ctx.symbols;
    const std::size_t n = prog.size();

    // ---- Per-instruction shape: IDs, AST node IDs, field syntax, opcode table ----
    std::vector<Operand> dest(n), a1(n), a2(n);
    for (std::size_t i = 0; i < n; ++i) {
        const IRInstruction& in = prog[i];
        const int id = static_cast<int>(i);
        if (in.irId != id) {
            return fail(out, id, "IR_ID " + std::to_string(in.irId) + " is not sequential (expected " +
                                 std::to_string(id) + ")");
        }
        if (in.astNodeId < -1 || (ctx.totalAstNodes >= 0 && in.astNodeId >= ctx.totalAstNodes)) {
            return fail(out, id, "AST_NODE_ID " + std::to_string(in.astNodeId) + " is not -1 or a node of the .ast");
        }
        for (const std::string* f : {&in.opcode, &in.dataType, &in.dest, &in.arg1, &in.arg2}) {
            if (!sym_schema::isClassBField(*f)) {
                return fail(out, id, "field '" + *f + "' violates Class B syntax");
            }
        }
        const auto spec = opcodeTable().find(in.opcode);
        if (spec == opcodeTable().end()) {
            return fail(out, id, "unknown OPCODE '" + in.opcode + "'");
        }
        if (!dtMatches(spec->second.dt, in.dataType)) {
            return fail(out, id, in.opcode + " has invalid DATA_TYPE '" + in.dataType + "'");
        }
        dest[i] = parseOperand(in.dest);
        a1[i] = parseOperand(in.arg1);
        a2[i] = parseOperand(in.arg2);
        const Slot slots[3] = {spec->second.dest, spec->second.arg1, spec->second.arg2};
        const Operand* ops[3] = {&dest[i], &a1[i], &a2[i]};
        const char* names[3] = {"DEST", "ARG1", "ARG2"};
        for (int k = 0; k < 3; ++k) {
            if (!slotMatches(slots[k], *ops[k])) {
                return fail(out, id, std::string(in.opcode) + " " + names[k] + " must be " + slotName(slots[k]));
            }
        }
    }

    // ---- Rule 1 blocks, Rule 2 temporaries, Rule 3 labels, Rule 5 returns ----------
    std::set<std::string> funcNames;
    std::set<std::string> labelsInFile;
    std::map<std::string, std::string> labelFunc;      // label -> enclosing function
    std::vector<std::string> funcOf(n);
    std::vector<std::string> retOf(n);
    bool inFunc = false;
    std::string curFunc;
    std::string curRet;
    std::set<long long> defined;
    long long nextTemp = 0;
    long long lastTemp = -1;

    for (std::size_t i = 0; i < n; ++i) {
        const IRInstruction& in = prog[i];
        const int id = static_cast<int>(i);
        if (in.opcode == "FUNC_BEGIN") {
            if (inFunc) {
                return fail(out, id, "FUNC_BEGIN of '" + dest[i].name + "' inside function '" + curFunc + "'");
            }
            if (!funcNames.insert(dest[i].name).second) {
                return fail(out, id, "function '" + dest[i].name + "' has more than one FUNC_BEGIN ... FUNC_END block");
            }
            inFunc = true;
            curFunc = dest[i].name;
            curRet = in.dataType;
            defined.clear();
            nextTemp = 0;
            lastTemp = -1;
        } else if (!inFunc) {
            return fail(out, id, in.opcode + " lies outside every FUNC_BEGIN ... FUNC_END block");
        }
        funcOf[i] = curFunc;
        retOf[i] = curRet;

        if (in.opcode == "FUNC_END") {
            if (dest[i].name != curFunc || in.dataType != curRet) {
                return fail(out, id, "FUNC_END does not match FUNC_BEGIN of '" + curFunc + "' (" + curRet + ")");
            }
            if (i == 0 || (prog[i - 1].opcode != "RET" && prog[i - 1].opcode != "RET_VOID")) {
                return fail(out, id, "the last instruction before FUNC_END of '" + curFunc + "' must be RET or RET_VOID");
            }
            inFunc = false;
            continue;
        }

        // Rule 2: every use of %tK follows its single definition in the same function
        for (const Operand* op : {&a1[i], &a2[i]}) {
            if (op->kind == Kind::Temp && defined.find(op->num) == defined.end()) {
                return fail(out, id, "temporary %t" + std::to_string(op->num) + " is used before it is defined in '" +
                                     curFunc + "'");
            }
        }
        if (dest[i].kind == Kind::Temp) {
            const long long k = dest[i].num;
            if (defined.find(k) != defined.end()) {
                return fail(out, id, "temporary %t" + std::to_string(k) + " is defined more than once");
            }
            if (!gapsAllowed && k != nextTemp) {
                return fail(out, id, "new temporary must be %t" + std::to_string(nextTemp) + ", found %t" + std::to_string(k));
            }
            if (gapsAllowed && k <= lastTemp) {
                return fail(out, id, "temporary numbers must increase; %t" + std::to_string(k) + " follows %t" +
                                     std::to_string(lastTemp));
            }
            defined.insert(k);
            lastTemp = k;
            nextTemp = k + 1;
        }

        // Rule 3: labels unique in the file
        if (in.opcode == "LABEL") {
            if (!labelsInFile.insert(dest[i].name).second) {
                return fail(out, id, "label '" + dest[i].name + "' is defined more than once");
            }
            labelFunc[dest[i].name] = curFunc;
        }

        // Rule 5: return consistency
        if (in.opcode == "RET" && (curRet == "khali" || in.dataType != curRet)) {
            return fail(out, id, "RET " + in.dataType + " does not match return type " + curRet + " of '" + curFunc + "'");
        }
        if (in.opcode == "RET_VOID" && curRet != "khali") {
            return fail(out, id, "RET_VOID in function '" + curFunc + "' returning " + curRet);
        }
    }
    if (inFunc) {
        return fail(out, static_cast<int>(n) - 1, "function '" + curFunc + "' has no FUNC_END");
    }

    // Rule 3: every JMP / JMP_FALSE target is a LABEL of the same function
    for (std::size_t i = 0; i < n; ++i) {
        if (prog[i].opcode == "JMP" || prog[i].opcode == "JMP_FALSE") {
            const auto it = labelFunc.find(dest[i].name);
            if (it == labelFunc.end() || it->second != funcOf[i]) {
                return fail(out, static_cast<int>(i), prog[i].opcode + " target '" + dest[i].name +
                                                      "' is not a LABEL of function '" + funcOf[i] + "'");
            }
        }
    }

    // Rule 4: PARAM grouping before CALL / CALL_VOID
    std::vector<bool> paramUsed(n, false);
    for (std::size_t i = 0; i < n; ++i) {
        if (prog[i].opcode != "CALL" && prog[i].opcode != "CALL_VOID") {
            continue;
        }
        const int id = static_cast<int>(i);
        const long long p = a2[i].num;
        if (p > static_cast<long long>(i)) {
            return fail(out, id, "CALL with argc:" + std::to_string(p) + " is not preceded by " + std::to_string(p) + " PARAM");
        }
        const std::size_t first = i - static_cast<std::size_t>(p);
        for (std::size_t k = 0; k < static_cast<std::size_t>(p); ++k) {
            const std::size_t j = first + k;
            if (prog[j].opcode != "PARAM" || a2[j].num != static_cast<long long>(k)) {
                return fail(out, id, "CALL with argc:" + std::to_string(p) + " must be immediately preceded by PARAM argc:0 .. argc:" +
                                     std::to_string(p - 1) + " in order");
            }
            paramUsed[j] = true;
        }
        if (first > 0 && prog[first - 1].opcode == "PARAM") {
            return fail(out, id, "more PARAM instructions precede the CALL than its argc:" + std::to_string(p));
        }
        if (st != nullptr) {
            const FunctionInfo* callee = nullptr;
            for (const FunctionInfo& f : st->functions) {
                if (f.funcName == a1[i].name) {
                    callee = &f;
                }
            }
            if (callee == nullptr) {
                return fail(out, id, "callee '" + a1[i].name + "' is not a function of .sym Section 2");
            }
            if (static_cast<long long>(callee->params.size()) != p) {
                return fail(out, id, "callee '" + callee->funcName + "' takes " + std::to_string(callee->params.size()) +
                                     " parameter(s), call passes argc:" + std::to_string(p));
            }
            if ((callee->returnType == "khali") != (prog[i].opcode == "CALL_VOID")) {
                return fail(out, id, "CALL_VOID must be used exactly for khali callees ('" + callee->funcName + "' returns " +
                                     callee->returnType + ")");
            }
            if (prog[i].opcode == "CALL" && prog[i].dataType != callee->returnType) {
                return fail(out, id, "CALL DATA_TYPE " + prog[i].dataType + " is not the callee return type " + callee->returnType);
            }
            for (std::size_t k = 0; k < static_cast<std::size_t>(p); ++k) {
                if (prog[first + k].dataType != callee->params[k].paramType) {
                    return fail(out, static_cast<int>(first + k), "PARAM DATA_TYPE " + prog[first + k].dataType +
                                                                  " is not parameter type " + callee->params[k].paramType);
                }
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (prog[i].opcode == "PARAM" && !paramUsed[i]) {
            return fail(out, static_cast<int>(i), "PARAM is not part of the contiguous group of a following CALL/CALL_VOID");
        }
    }

    // Rule 6: sym: and field: operands agree with .sym Sections 4 and 1
    if (st != nullptr) {
        for (std::size_t i = 0; i < n; ++i) {
            const int id = static_cast<int>(i);
            for (const Operand* op : {&dest[i], &a1[i], &a2[i]}) {
                if (op->kind == Kind::Sym) {
                    if (op->num >= static_cast<long long>(st->symbols.size())) {
                        return fail(out, id, "sym:" + std::to_string(op->num) + " is not a symbol of .sym Section 4");
                    }
                    const SymbolTableEntry& sy = st->symbols[static_cast<std::size_t>(op->num)];
                    if (sy.identName != op->name || sy.enclosingFunc != funcOf[i]) {
                        return fail(out, id, "sym:" + std::to_string(op->num) + ":" + op->name + " does not match symbol " +
                                             sy.identName + " of function " + sy.enclosingFunc + " (used in " + funcOf[i] + ")");
                    }
                } else if (op->kind == Kind::Field) {
                    if (op->num >= static_cast<long long>(st->structs.size())) {
                        return fail(out, id, "field: STRUCT_ID " + std::to_string(op->num) + " is not in .sym Section 1");
                    }
                    const StructInfo& s = st->structs[static_cast<std::size_t>(op->num)];
                    if (s.structName != op->name || op->num2 >= static_cast<long long>(s.fields.size()) ||
                        s.fields[static_cast<std::size_t>(op->num2)].fieldName != op->name2) {
                        return fail(out, id, "field operand does not match struct " + s.structName + " of .sym Section 1");
                    }
                }
            }
            if (prog[i].opcode == "FIELD_LOAD" || prog[i].opcode == "FIELD_STORE") {
                const Operand& var = (prog[i].opcode == "FIELD_LOAD") ? a1[i] : dest[i];
                const Operand& fld = (prog[i].opcode == "FIELD_LOAD") ? a2[i] : a1[i];
                const StructInfo& s = st->structs[static_cast<std::size_t>(fld.num)];
                if (prog[i].dataType != s.fields[static_cast<std::size_t>(fld.num2)].fieldType) {
                    return fail(out, id, prog[i].opcode + " DATA_TYPE " + prog[i].dataType + " is not the field type " +
                                         s.fields[static_cast<std::size_t>(fld.num2)].fieldType);
                }
                if (st->symbols[static_cast<std::size_t>(var.num)].dataType != "struct " + s.structName) {
                    return fail(out, id, prog[i].opcode + " struct variable '" + var.name + "' is not of type struct " + s.structName);
                }
            }
        }
    }

    // Operand typing (23-opcode table: every value operand has type DATA_TYPE).
    // A temporary has the DATA_TYPE of its defining instruction (BOOL_COND for
    // CMP_*); with a .sym, a sym: value operand or ASSIGN destination has the
    // DATA_TYPE of its Section 4 symbol. Literals carry no type of their own.
    std::map<long long, std::string> tempType;
    for (std::size_t i = 0; i < n; ++i) {
        const IRInstruction& in = prog[i];
        const int id = static_cast<int>(i);
        if (in.opcode == "FUNC_BEGIN") {
            tempType.clear();
            continue;
        }
        const bool isCmp = startsWith(in.opcode, "CMP_");
        const bool isArith = in.opcode == "ADD" || in.opcode == "SUB" || in.opcode == "MUL" || in.opcode == "DIV";
        std::vector<const Operand*> values;
        if (isArith || isCmp) {
            values = {&a1[i], &a2[i]};
        } else if (in.opcode == "FIELD_STORE") {
            values = {&a2[i]};
        } else if (in.opcode == "ASSIGN" || in.opcode == "JMP_FALSE" || in.opcode == "PARAM" || in.opcode == "RET") {
            values = {&a1[i]};
        }
        if (in.opcode == "ASSIGN" && dest[i].kind == Kind::Sym) {
            values.push_back(&dest[i]);
        }
        for (const Operand* op : values) {
            if (op->kind == Kind::Temp) {
                const std::string& t = tempType[op->num];
                if (t != in.dataType) {
                    return fail(out, id, in.opcode + " " + in.dataType + " uses temporary %t" + std::to_string(op->num) +
                                         " of type " + t);
                }
            } else if (op->kind == Kind::Sym && st != nullptr) {
                const SymbolTableEntry& sy = st->symbols[static_cast<std::size_t>(op->num)];
                if (sy.dataType != in.dataType) {
                    return fail(out, id, in.opcode + " " + in.dataType + " uses sym:" + std::to_string(op->num) + ":" +
                                         sy.identName + " of type " + sy.dataType);
                }
            }
        }
        if (dest[i].kind == Kind::Temp) {
            tempType[dest[i].num] = isCmp ? std::string("BOOL_COND") : in.dataType;
        }
    }
    return true;
}

} // namespace ir_schema
