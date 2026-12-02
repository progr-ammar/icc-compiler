#ifndef ICC_ASM_SCHEMA_H
#define ICC_ASM_SCHEMA_H

#include <string>

#include "asm.h"

// Shared structured-assembly rules (Specification v1.4, Sections 5.1, 5.6-B/C and 5.7).
// Used by AsmWriter (before serializing) and AsmReader (after deserializing) so
// both sides of every .asm stage file enforce exactly the same invariants.
namespace asm_schema {

// ICC_CG1_ASM, ICC_CG2_ASM, ICC_OPT1_ASM, ICC_OPT2_ASM or ICC_LINKED_ASM
bool isValidTag(const std::string& tag);

// Class D (Section 5.1): ^[A-Za-z0-9_.@%+\[\] -]+$ or "@NONE"; no leading or
// trailing space (the " | " framing could not round-trip one).
bool isClassDField(const std::string& s);

// Class C (Section 5.1): ^[A-Za-z0-9_:,+-]+$ or "@NONE"
bool isClassCField(const std::string& s);

// Canonical NASM text rebuilt from a record's metadata (Section 5.6-C rule 6):
// "section X" / "global X" / "extern X", "<LABEL>:", "<OP>", "<OP> <OP1>" or
// "<OP> <OP1>, <OP2>". Returns "" when the metadata cannot form a canonical text.
std::string canonicalText(const AsmRecord& r);

// Optional cross-file context: the module's .ast node count (rule 4). Ignored for
// ICC_LINKED_ASM, where AST IDs of several modules coexist.
struct Context {
    int totalAstNodes = -1;   // < 0: only AST_NODE_ID >= -1 is checked
};

// Location of a failure: index of the offending counted record, or -1 for the
// header / memory map.
struct Violation {
    int index = -1;
    std::string message;
};

// Validates a complete module against Section 5.6-C rules 1-7 (field syntax,
// directives, AST IDs, labels and jump/call targets, NASM-text consistency and
// the memory map). Record IDs must already be 0 .. records.size()-1.
bool validateModule(const AsmModule& module, const Context& context, Violation& out);

} // namespace asm_schema

#endif // ICC_ASM_SCHEMA_H
