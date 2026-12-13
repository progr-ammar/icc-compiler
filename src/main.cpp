// icc — ITU Compiler Collection command-line driver (all phases: front end, IR Builder, Optimizer 1,
// CodeGen 1 and 2, Optimizer 2, Linker and the external nasm / gcc PE32 build).
//
// Implements the file-decoupled front end of Specification v1.4, Section 1.1:
//
//   <prog>.citu --Lexer--> LexWriter --> <prog>.lex
//   <prog>.lex  --LexReader--> Parser --> AstWriter --> <prog>.ast
//   <prog>.ast (+ <prog>.lex, + earlier units' .sym)
//       --AstReader / LexReader / SymReader--> SemanticAnalyzer --SymWriter--> <prog>.sym
//   <prog>.ast + <prog>.sym --AstReader / SymReader--> IrBuilder --IrWriter--> <prog>.ir
//   <prog>.ir + <prog>.sym  --IrReader / SymReader--> Optimizer1 --IrWriter--> <prog>.opt1.ir
//   <prog>.opt1.ir + <prog>.sym --IrReader / SymReader--> CodeGen1 --AsmWriter--> <prog>.cg1.asm
//   <prog>.cg1.asm          --AsmReader-->             CodeGen2 --AsmWriter--> <prog>.cg2.asm
//   <prog>.cg2.asm          --AsmReader-->             Optimizer2 --AsmWriter--> <prog>.opt2.asm
//   every <prog>.opt2.asm + <prog>.sym --AsmReader / SymReader--> Linker --AsmWriter--> <out>.linked.asm
//   <out>.linked.asm --nasm -f win32--> <out>.obj --gcc -m32 -nostdlib -lkernel32--> <out>.exe
//
// No stage receives another stage's in-memory data: each one is handed only file
// paths and reconstructs its input with the matching Reader.

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "ast_reader.h"
#include "ast_writer.h"
#include "codegen1.h"
#include "codegen2.h"
#include "ir_builder.h"
#include "linker.h"
#include "optimizer1.h"
#include "optimizer2.h"
#include "lex_writer.h"
#include "lexer.h"
#include "parser.h"
#include "semantic_analyzer.h"

namespace {

const char* const kVersion =
    "icc 1.0.0 (Phases 2-8: Lexer, LL(1) Parser, AST, Semantic Analyzer, IR Builder, Optimizer 1, CodeGen 1, "
    "CodeGen 2, Optimizer 2, Linker; Citu spec v1.4)";

enum ExitCode {
    kExitOk = 0,
    kExitCompileError = 1,  // lexical, syntax, semantic or intermediate-file validation error
    kExitUsage = 2,         // bad command line
    kExitIo = 3             // cannot read source / write intermediate file
};

enum class StopAfter { Lex, Parse, Sema, Ir, Opt1, Cg1, Cg2, Opt2, Link, Exe };

struct Options {
    std::vector<std::string> inputs;
    std::string outDir;              // empty => alongside each source file
    StopAfter stopAfter = StopAfter::Opt2;
    bool stopAfterGiven = false;     // --stop-after appeared on the command line
    std::string output;              // -o <path>; empty => no executable requested
    bool quiet = false;
};

void printUsage(std::ostream& os) {
    os << "Usage: icc [options] <file.citu> [<file.citu> ...]\n"
          "\n"
          "Runs the front end on each source file, in command-line order:\n"
          "  <file>.citu -> <file>.lex (Lexer + LexWriter)\n"
          "  <file>.lex  -> <file>.ast (LexReader + LL(1) Parser + AstWriter)\n"
          "  <file>.ast  -> <file>.sym (AstReader + Semantic Analyzer + SymWriter)\n"
          "  <file>.ast + <file>.sym -> <file>.ir (AstReader + SymReader + IR Builder + IrWriter)\n"
          "  <file>.ir + <file>.sym  -> <file>.opt1.ir (IrReader + SymReader + Optimizer 1 + IrWriter)\n"
          "  <file>.opt1.ir + <file>.sym -> <file>.cg1.asm (IrReader + SymReader + CodeGen 1 + AsmWriter)\n"
          "  <file>.cg1.asm          -> <file>.cg2.asm (AsmReader + CodeGen 2 + AsmWriter)\n"
          "  <file>.cg2.asm          -> <file>.opt2.asm (AsmReader + Optimizer 2 + AsmWriter)\n"
          "With -o <out>.exe (or --stop-after link), every <file>.opt2.asm and <file>.sym\n"
          "is then linked (Linker + AsmWriter) into <out>.linked.asm, and with -o the external\n"
          "tools build the PE32 executable:\n"
          "  nasm -f win32 <out>.linked.asm -o <out>.obj\n"
          "  gcc -m32 -nostdlib -Wl,-e,_start <out>.obj -lkernel32 -o <out>.exe\n"
          "Files on one command line form one program: each file imports Sections 1-2\n"
          "of the .sym files of the files before it, so providers must come first.\n"
          "If a file fails semantic analysis, IR building or code generation, the files after it are\n"
          "not compiled.\n"
          "\n"
          "Options:\n"
          "  -d, --out-dir <dir>     Write .lex/.ast/.sym/.ir/.opt1.ir/.cg1.asm/.cg2.asm/.opt2.asm into <dir>\n"
          "                          (must exist).\n"
          "                          Default: the directory of each source file.\n"
          "  --stop-after <stage>    'lex', 'parse', 'sema', 'ir', 'opt1', 'cg1', 'cg2', 'opt2' (default\n"
          "                          without -o) or 'link' (write <out>.linked.asm only).\n"
          "  -o <out>[.exe]          Link the program and build <out>.linked.asm, <out>.obj and\n"
          "                          <out>.exe. A bare file name is placed in the -d directory.\n"
          "                          Without -o, --stop-after link names <out> after the first input.\n"
          "  -q, --quiet             Print diagnostics only.\n"
          "  -h, --help              Show this help.\n"
          "  --version               Show version information.\n"
          "\n"
          "Exit status: 0 success, 1 lexical/syntax/semantic/linker/format error, 2 usage error,\n"
          "3 I/O error, or nasm / gcc missing or failing.\n";
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Splits "dir/sub/prog.citu" into directory "dir/sub/" (with trailing separator,
// or empty) and base name "prog.citu". Accepts both '/' and '\\'.
void splitPath(const std::string& path, std::string& dirOut, std::string& baseOut) {
    const std::size_t sep = path.find_last_of("/\\");
    if (sep == std::string::npos) {
        dirOut.clear();
        baseOut = path;
    } else {
        dirOut = path.substr(0, sep + 1);
        baseOut = path.substr(sep + 1);
    }
}

std::string joinDir(const std::string& dir, const std::string& name) {
    if (dir.empty()) {
        return name;
    }
    const char last = dir.back();
    return (last == '/' || last == '\\') ? dir + name : dir + "/" + name;
}

bool readWholeFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) {
        return false;
    }
    out = ss.str();
    return true;
}

bool fileExists(const std::string& path) {
    std::ifstream in(path, std::ios::in | std::ios::binary);
    return in.is_open();
}

// Output paths for one input file
struct UnitPaths {
    std::string source;
    std::string baseName;   // "prog.citu"
    std::string lex;
    std::string ast;
    std::string sym;
    std::string ir;
    std::string opt1;
    std::string cg1;
    std::string cg2;
    std::string opt2;
};

UnitPaths unitPathsFor(const std::string& sourcePath, const Options& opts) {
    UnitPaths p;
    std::string srcDir;
    splitPath(sourcePath, srcDir, p.baseName);
    const std::string stem = p.baseName.substr(0, p.baseName.size() - std::string(".citu").size());
    const std::string outDir = opts.outDir.empty() ? srcDir : opts.outDir;
    p.source = sourcePath;
    p.lex = joinDir(outDir, stem + ".lex");
    p.ast = joinDir(outDir, stem + ".ast");
    p.sym = joinDir(outDir, stem + ".sym");
    p.ir = joinDir(outDir, stem + ".ir");
    p.opt1 = joinDir(outDir, stem + ".opt1.ir");
    p.cg1 = joinDir(outDir, stem + ".cg1.asm");
    p.cg2 = joinDir(outDir, stem + ".cg2.asm");
    p.opt2 = joinDir(outDir, stem + ".opt2.asm");
    return p;
}

// Returns kExitOk on success, otherwise the exit code describing the failure.
int parseArguments(int argc, char** argv, Options& opts, bool& exitEarly) {
    exitEarly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage(std::cout);
            exitEarly = true;
            return kExitOk;
        }
        if (arg == "--version") {
            std::cout << kVersion << "\n";
            exitEarly = true;
            return kExitOk;
        }
        if (arg == "-q" || arg == "--quiet") {
            opts.quiet = true;
            continue;
        }
        if (arg == "-d" || arg == "--out-dir") {
            if (i + 1 >= argc) {
                std::cerr << "icc: error: " << arg << " requires a directory argument\n";
                return kExitUsage;
            }
            opts.outDir = argv[++i];
            continue;
        }
        if (arg == "--stop-after") {
            if (i + 1 >= argc) {
                std::cerr << "icc: error: --stop-after requires 'lex', 'parse', 'sema', 'ir', 'opt1', 'cg1', 'cg2', "
                             "'opt2' or 'link'\n";
                return kExitUsage;
            }
            const std::string stage = argv[++i];
            if (stage == "lex") {
                opts.stopAfter = StopAfter::Lex;
            } else if (stage == "parse") {
                opts.stopAfter = StopAfter::Parse;
            } else if (stage == "sema") {
                opts.stopAfter = StopAfter::Sema;
            } else if (stage == "ir") {
                opts.stopAfter = StopAfter::Ir;
            } else if (stage == "opt1") {
                opts.stopAfter = StopAfter::Opt1;
            } else if (stage == "cg1") {
                opts.stopAfter = StopAfter::Cg1;
            } else if (stage == "cg2") {
                opts.stopAfter = StopAfter::Cg2;
            } else if (stage == "opt2") {
                opts.stopAfter = StopAfter::Opt2;
            } else if (stage == "link") {
                opts.stopAfter = StopAfter::Link;
            } else {
                std::cerr << "icc: error: unknown stage '" << stage
                          << "' (expected 'lex', 'parse', 'sema', 'ir', 'opt1', 'cg1', 'cg2', 'opt2' or 'link')\n";
                return kExitUsage;
            }
            opts.stopAfterGiven = true;
            continue;
        }
        if (arg == "-o") {
            if (i + 1 >= argc) {
                std::cerr << "icc: error: -o requires an output path (for example app.exe)\n";
                return kExitUsage;
            }
            opts.output = argv[++i];
            if (opts.output.empty() || opts.output.find_first_of("\"%") != std::string::npos) {
                std::cerr << "icc: error: -o path must not be empty or contain '\"' or '%'\n";
                return kExitUsage;
            }
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            std::cerr << "icc: error: unknown option '" << arg << "'\n";
            return kExitUsage;
        }
        opts.inputs.push_back(arg);
    }

    if (opts.inputs.empty()) {
        std::cerr << "icc: error: no input files\n";
        printUsage(std::cerr);
        return kExitUsage;
    }
    if (!opts.output.empty()) {
        if (!opts.stopAfterGiven) {
            opts.stopAfter = StopAfter::Exe;
        } else if (opts.stopAfter != StopAfter::Link) {
            std::cerr << "icc: error: -o needs the link stage; combine it only with --stop-after link\n";
            return kExitUsage;
        }
    }
    std::set<std::string> outputs;
    for (const std::string& in : opts.inputs) {
        if (!endsWith(in, ".citu")) {
            std::cerr << "icc: error: input '" << in << "' does not have the .citu extension\n";
            return kExitUsage;
        }
        if (!outputs.insert(unitPathsFor(in, opts).ast).second) {
            std::cerr << "icc: error: input '" << in
                      << "' would overwrite the outputs of an earlier input with the same name\n";
            return kExitUsage;
        }
    }
    return kExitOk;
}

// Stages 1-2 for one source file: .citu -> .lex -> .ast (or .lex only).
int runFrontEnd(const UnitPaths& p, const Options& opts, std::size_t& tokenCount, std::size_t& nodeCount) {
    // Remove stale .lex/.ast of a previous run so a failed stage can never leave
    // an older, unrelated .lex/.ast behind that looks like this run's output.
    std::remove(p.lex.c_str());
    std::remove(p.ast.c_str());

    std::string source;
    if (!readWholeFile(p.source, source)) {
        std::cerr << "icc: error: cannot read source file '" << p.source << "'\n";
        return kExitIo;
    }

    Lexer lexer(source, p.baseName);
    if (!lexer.scanTokens()) {
        std::cerr << lexer.getErrorMessage() << "\n";
        return kExitCompileError;
    }
    LexWriter lexWriter;
    if (!lexWriter.write(p.lex, p.baseName, lexer.getTokens())) {
        std::cerr << "icc: error: " << lexWriter.getErrorMessage() << "\n";
        return lexWriter.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    tokenCount = lexer.getTokens().size();
    if (opts.stopAfter == StopAfter::Lex) {
        return kExitOk;
    }

    Parser parser;
    if (!parser.parseFromLexFile(p.lex)) {
        std::cerr << parser.getErrorMessage() << "\n";
        return parser.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    AstWriter astWriter;
    if (!astWriter.write(p.ast, parser.getSourceFilename(), parser.getAstNodes())) {
        std::cerr << "icc: error: " << astWriter.getErrorMessage() << "\n";
        return astWriter.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    AstReader verifier;
    if (!verifier.read(p.ast) || verifier.getAstNodes().size() != parser.getAstNodes().size()) {
        std::cerr << "icc: internal error: written .ast failed re-validation: "
                  << verifier.getErrorMessage() << "\n";
        return kExitCompileError;
    }
    nodeCount = parser.getAstNodes().size();
    return kExitOk;
}

void noteKeptStale(const std::string& path, const UnitPaths& p) {
    if (fileExists(path)) {
        std::cerr << "icc: note: existing '" << path << "' from an earlier run was left unchanged; "
                     "it does not correspond to the current '" << p.source << "'\n";
    }
}

void noteKeptStaleSym(const UnitPaths& p) {
    noteKeptStale(p.sym, p);
}

// Stage 3: .ast (+ .lex, + earlier .sym) -> .sym.
// The .sym is first written to '<stem>.sym.tmp' and only renamed over '<stem>.sym'
// after SymWriter succeeds, so a failed analysis or write never leaves a new or
// partial .sym behind, and never deletes a pre-existing one.
int runSemantic(const UnitPaths& p, const std::vector<std::string>& earlierSyms, std::size_t& symbolCount) {
    SemanticAnalyzer analyzer;
    if (!analyzer.analyze(p.ast, p.lex, earlierSyms)) {
        std::cerr << analyzer.getErrorMessage() << "\n";
        noteKeptStaleSym(p);
        return analyzer.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }

    const std::string tmp = p.sym + ".tmp";
    std::remove(tmp.c_str());
    if (!analyzer.writeSym(tmp)) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: " << analyzer.getErrorMessage() << "\n";
        noteKeptStaleSym(p);
        return analyzer.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    std::remove(p.sym.c_str());
    if (std::rename(tmp.c_str(), p.sym.c_str()) != 0) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: cannot move '" << tmp << "' to '" << p.sym << "'\n";
        return kExitIo;
    }
    symbolCount = analyzer.getSymbolTable().symbols.size();
    return kExitOk;
}

// Stage 4B: .ast + .sym -> .ir (target-neutral IR, Decision C1 = Option A).
// Same safe-write convention as the .sym: '<stem>.ir.tmp' is renamed over
// '<stem>.ir' only after IrWriter succeeds; a failure never deletes an old .ir.
int runIrBuild(const UnitPaths& p, std::size_t& instrCount) {
    IrBuilder builder;
    if (!builder.build(p.ast, p.sym)) {
        std::cerr << builder.getErrorMessage() << "\n";
        noteKeptStale(p.ir, p);
        return builder.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }

    const std::string tmp = p.ir + ".tmp";
    std::remove(tmp.c_str());
    if (!builder.writeIr(tmp)) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: " << builder.getErrorMessage() << "\n";
        noteKeptStale(p.ir, p);
        return builder.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    std::remove(p.ir.c_str());
    if (std::rename(tmp.c_str(), p.ir.c_str()) != 0) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: cannot move '" << tmp << "' to '" << p.ir << "'\n";
        return kExitIo;
    }
    instrCount = builder.getInstructions().size();
    return kExitOk;
}

// Phase 6: .ir + .sym -> .opt1.ir (Optimizer 1, target-neutral, Section 5.5).
// Same safe-write convention: '<stem>.opt1.ir.tmp' is renamed over '<stem>.opt1.ir'
// only after IrWriter succeeds; a failure never deletes an older .opt1.ir.
int runOptimizer1(const UnitPaths& p, std::size_t& instrCount) {
    Optimizer1 optimizer;
    if (!optimizer.optimize(p.ir, p.sym)) {
        std::cerr << optimizer.getErrorMessage() << "\n";
        noteKeptStale(p.opt1, p);
        return optimizer.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }

    const std::string tmp = p.opt1 + ".tmp";
    std::remove(tmp.c_str());
    if (!optimizer.writeOpt1(tmp)) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: " << optimizer.getErrorMessage() << "\n";
        noteKeptStale(p.opt1, p);
        return optimizer.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    std::remove(p.opt1.c_str());
    if (std::rename(tmp.c_str(), p.opt1.c_str()) != 0) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: cannot move '" << tmp << "' to '" << p.opt1 << "'\n";
        return kExitIo;
    }
    instrCount = optimizer.getInstructions().size();
    return kExitOk;
}

// Stage 4C: .opt1.ir + .sym -> .cg1.asm (CodeGen 1, 32-bit x86 NASM, Section 5.6;
// Option A: CodeGen 1 lowers the Optimizer 1 output).
// Same safe-write convention: '<stem>.cg1.asm.tmp' is renamed over '<stem>.cg1.asm'
// only after AsmWriter succeeds; a failure never deletes an older .cg1.asm.
int runCodeGen1(const UnitPaths& p, std::size_t& recordCount) {
    CodeGen1 codegen;
    if (!codegen.generate(p.opt1, p.sym)) {
        std::cerr << codegen.getErrorMessage() << "\n";
        noteKeptStale(p.cg1, p);
        return codegen.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }

    const std::string tmp = p.cg1 + ".tmp";
    std::remove(tmp.c_str());
    if (!codegen.writeAsm(tmp)) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: " << codegen.getErrorMessage() << "\n";
        noteKeptStale(p.cg1, p);
        return codegen.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    std::remove(p.cg1.c_str());
    if (std::rename(tmp.c_str(), p.cg1.c_str()) != 0) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: cannot move '" << tmp << "' to '" << p.cg1 << "'\n";
        return kExitIo;
    }
    recordCount = codegen.getModule().records.size();
    return kExitOk;
}

// Phase 5: .cg1.asm -> .cg2.asm (CodeGen 2, Section 5.6-E). Same safe-write
// convention: '<stem>.cg2.asm.tmp' is renamed over '<stem>.cg2.asm' only after
// AsmWriter succeeds; a failure never deletes an older .cg2.asm.
int runCodeGen2(const UnitPaths& p, std::size_t& recordCount) {
    CodeGen2 codegen;
    if (!codegen.generate(p.cg1)) {
        std::cerr << codegen.getErrorMessage() << "\n";
        noteKeptStale(p.cg2, p);
        return codegen.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }

    const std::string tmp = p.cg2 + ".tmp";
    std::remove(tmp.c_str());
    if (!codegen.writeAsm(tmp)) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: " << codegen.getErrorMessage() << "\n";
        noteKeptStale(p.cg2, p);
        return codegen.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    std::remove(p.cg2.c_str());
    if (std::rename(tmp.c_str(), p.cg2.c_str()) != 0) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: cannot move '" << tmp << "' to '" << p.cg2 << "'\n";
        return kExitIo;
    }
    recordCount = codegen.getModule().records.size();
    return kExitOk;
}

// Phase 7: .cg2.asm -> .opt2.asm (Optimizer 2, Section 5.6-E). Same safe-write
// convention: '<stem>.opt2.asm.tmp' is renamed over '<stem>.opt2.asm' only after
// AsmWriter succeeds; a failure never deletes an older .opt2.asm.
int runOptimizer2(const UnitPaths& p, std::size_t& recordCount) {
    Optimizer2 optimizer;
    if (!optimizer.optimize(p.cg2)) {
        std::cerr << optimizer.getErrorMessage() << "\n";
        noteKeptStale(p.opt2, p);
        return optimizer.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }

    const std::string tmp = p.opt2 + ".tmp";
    std::remove(tmp.c_str());
    if (!optimizer.writeAsm(tmp)) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: " << optimizer.getErrorMessage() << "\n";
        noteKeptStale(p.opt2, p);
        return optimizer.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    std::remove(p.opt2.c_str());
    if (std::rename(tmp.c_str(), p.opt2.c_str()) != 0) {
        std::remove(tmp.c_str());
        std::cerr << "icc: error: cannot move '" << tmp << "' to '" << p.opt2 << "'\n";
        return kExitIo;
    }
    recordCount = optimizer.getModule().records.size();
    return kExitOk;
}

// ---------------------------------------------------------------------------
// Phase 8: linking and the external PE32 build
// ---------------------------------------------------------------------------

// <out> without extension: from -o (a trailing .exe removed; a bare name goes into the
// -d directory), otherwise named after the first input in its output directory
std::string outputBase(const Options& opts) {
    if (!opts.output.empty()) {
        std::string base = opts.output;
        if (base.size() > 4) {
            std::string ext = base.substr(base.size() - 4);
            for (char& c : ext) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (ext == ".exe") {
                base.erase(base.size() - 4);
            }
        }
        if (base.find_first_of("/\\") == std::string::npos && !opts.outDir.empty()) {
            base = joinDir(opts.outDir, base);
        }
        return base;
    }
    const UnitPaths first = unitPathsFor(opts.inputs.front(), opts);
    return first.ast.substr(0, first.ast.size() - std::string(".ast").size());
}

void noteKeptStaleOutput(const std::string& path) {
    if (fileExists(path)) {
        std::cerr << "icc: note: existing '" << path << "' from an earlier run was left unchanged; "
                     "it does not correspond to the current program\n";
    }
}

// Every argument quoted. On Windows std::system() runs `cmd /c <line>`, and cmd strips
// the first and the last quote of the line when it starts with a quote, so the whole
// line is wrapped in one more pair of quotes; paths with spaces then reach the tool
// intact ('"' and '%' are refused in -o paths).
std::string commandLine(const std::vector<std::string>& args, bool silent) {
    std::string line;
    for (const std::string& a : args) {
        line += (line.empty() ? "\"" : " \"") + a + "\"";
    }
#ifdef _WIN32
    if (silent) {
        line += " >NUL 2>&1";
    }
    return "\"" + line + "\"";
#else
    if (silent) {
        line += " >/dev/null 2>&1";
    }
    return line;
#endif
}

int runTool(const std::vector<std::string>& args, bool silent = false) {
    std::cout.flush();
    std::cerr.flush();
    return std::system(commandLine(args, silent).c_str());
}

bool toolAvailable(const std::string& tool, const std::string& versionFlag) {
    return runTool({tool, versionFlag}, true) == 0;
}

// Replaces `finalPath` by `tmpPath` (only called after the tool or writer succeeded)
bool moveIntoPlace(const std::string& tmpPath, const std::string& finalPath) {
    std::remove(finalPath.c_str());
    if (std::rename(tmpPath.c_str(), finalPath.c_str()) != 0) {
        std::remove(tmpPath.c_str());
        std::cerr << "icc: error: cannot move '" << tmpPath << "' to '" << finalPath << "'\n";
        return false;
    }
    return true;
}

int runLinkAndBuild(const Options& opts) {
    const std::string base = outputBase(opts);
    const std::string linked = base + ".linked.asm";
    const std::string obj = base + ".obj";
    const std::string exe = base + ".exe";
    const bool buildExe = opts.stopAfter == StopAfter::Exe;

    std::vector<Linker::Unit> units;
    for (const std::string& input : opts.inputs) {
        const UnitPaths p = unitPathsFor(input, opts);
        units.push_back(Linker::Unit{p.opt2, p.sym});
    }
    Linker linker;
    if (!linker.link(units)) {
        std::cerr << linker.getErrorMessage() << "\n";
        noteKeptStaleOutput(linked);
        if (buildExe) {
            noteKeptStaleOutput(obj);
            noteKeptStaleOutput(exe);
        }
        return linker.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    const std::string linkedTmp = linked + ".tmp";
    std::remove(linkedTmp.c_str());
    if (!linker.writeLinked(linkedTmp)) {
        std::remove(linkedTmp.c_str());
        std::cerr << "icc: error: " << linker.getErrorMessage() << "\n";
        noteKeptStaleOutput(linked);
        return linker.getErrorCode().empty() ? kExitIo : kExitCompileError;
    }
    if (!moveIntoPlace(linkedTmp, linked)) {
        return kExitIo;
    }
    if (!opts.quiet) {
        std::cout << "linked " << opts.inputs.size() << " module(s): " << linker.getModule().records.size()
                  << " asm records -> " << linked << "\n";
    }
    if (!buildExe) {
        return kExitOk;
    }

    // External toolchain (Section 5.7-D; Decision C2 = external tools)
    for (const auto& tool : {std::make_pair(std::string("nasm"), std::string("-v")),
                             std::make_pair(std::string("gcc"), std::string("--version"))}) {
        if (!toolAvailable(tool.first, tool.second)) {
            std::cerr << "icc: error: '" << tool.first << "' was not found on PATH; it is needed to build '" << exe
                      << "' (" << linked << " was written)\n";
            noteKeptStaleOutput(obj);
            noteKeptStaleOutput(exe);
            return kExitIo;
        }
    }
    const std::string objTmp = base + ".tmp.obj";
    std::remove(objTmp.c_str());
    if (runTool({"nasm", "-f", "win32", linked, "-o", objTmp}) != 0) {
        std::remove(objTmp.c_str());
        std::cerr << "icc: error: nasm -f win32 failed on '" << linked << "'\n";
        noteKeptStaleOutput(obj);
        noteKeptStaleOutput(exe);
        return kExitIo;
    }
    if (!moveIntoPlace(objTmp, obj)) {
        return kExitIo;
    }
    const std::string exeTmp = base + ".tmp.exe";
    std::remove(exeTmp.c_str());
    if (runTool({"gcc", "-m32", "-nostdlib", "-Wl,-e,_start", obj, "-lkernel32", "-o", exeTmp}) != 0) {
        std::remove(exeTmp.c_str());
        std::cerr << "icc: error: gcc could not link '" << obj << "' into a PE32 executable\n";
        noteKeptStaleOutput(exe);
        return kExitIo;
    }
    if (!moveIntoPlace(exeTmp, exe)) {
        return kExitIo;
    }
    if (!opts.quiet) {
        std::cout << "built " << obj << " and " << exe << "\n";
    }
    return kExitOk;
}

} // namespace

int main(int argc, char** argv) {
    Options opts;
    bool exitEarly = false;
    const int argStatus = parseArguments(argc, argv, opts, exitEarly);
    if (argStatus != kExitOk || exitEarly) {
        return argStatus;
    }

    int worst = kExitOk;
    std::vector<std::string> earlierSyms;   // .sym files produced so far, in command-line order
    bool semanticChainBroken = false;

    for (const std::string& input : opts.inputs) {
        const UnitPaths p = unitPathsFor(input, opts);

        if (semanticChainBroken) {
            std::cerr << "icc: note: '" << input << "' was not compiled because an earlier file "
                         "on the command line failed (later files import earlier .sym files)\n";
            continue;
        }

        std::size_t tokens = 0;
        std::size_t nodes = 0;
        int status = runFrontEnd(p, opts, tokens, nodes);
        std::size_t symbols = 0;
        std::size_t instrs = 0;
        std::size_t optInstrs = 0;
        std::size_t records = 0;
        std::size_t records2 = 0;
        std::size_t records3 = 0;
        const bool runSema = opts.stopAfter >= StopAfter::Sema;
        const bool runIr = opts.stopAfter >= StopAfter::Ir;
        const bool runOpt1 = opts.stopAfter >= StopAfter::Opt1;
        const bool runCg1 = opts.stopAfter >= StopAfter::Cg1;
        const bool runCg2 = opts.stopAfter >= StopAfter::Cg2;
        const bool runOpt2 = opts.stopAfter >= StopAfter::Opt2;
        // Each stage runs only if every earlier stage succeeded; a stage that is not
        // reached says so when an older output file of it is left in place.
        if (status == kExitOk && runSema) {
            status = runSemantic(p, earlierSyms, symbols);
        } else if (status != kExitOk && runSema) {
            noteKeptStaleSym(p);
        }
        if (status == kExitOk && runIr) {
            status = runIrBuild(p, instrs);
        } else if (status != kExitOk && runIr) {
            noteKeptStale(p.ir, p);
        }
        if (status == kExitOk && runOpt1) {
            status = runOptimizer1(p, optInstrs);
        } else if (status != kExitOk && runOpt1) {
            noteKeptStale(p.opt1, p);
        }
        if (status == kExitOk && runCg1) {
            status = runCodeGen1(p, records);
        } else if (status != kExitOk && runCg1) {
            noteKeptStale(p.cg1, p);
        }
        if (status == kExitOk && runCg2) {
            status = runCodeGen2(p, records2);
        } else if (status != kExitOk && runCg2) {
            noteKeptStale(p.cg2, p);
        }
        if (status == kExitOk && runOpt2) {
            status = runOptimizer2(p, records3);
        } else if (status != kExitOk && runOpt2) {
            noteKeptStale(p.opt2, p);
        }

        if (status != kExitOk) {
            if (status > worst) {
                worst = status;
            }
            if (runSema) {
                semanticChainBroken = true;
            }
            continue;
        }

        if (runSema) {
            earlierSyms.push_back(p.sym);
        }
        if (!opts.quiet) {
            std::cout << input << ": " << tokens << " tokens -> " << p.lex;
            if (opts.stopAfter != StopAfter::Lex) {
                std::cout << "; " << nodes << " AST nodes -> " << p.ast;
            }
            if (runSema) {
                std::cout << "; " << symbols << " symbols -> " << p.sym;
            }
            if (runIr) {
                std::cout << "; " << instrs << " IR instructions -> " << p.ir;
            }
            if (runOpt1) {
                std::cout << "; " << optInstrs << " optimized IR instructions -> " << p.opt1;
            }
            if (runCg1) {
                std::cout << "; " << records << " asm records -> " << p.cg1;
            }
            if (runCg2) {
                std::cout << "; " << records2 << " asm records -> " << p.cg2;
            }
            if (runOpt2) {
                std::cout << "; " << records3 << " asm records -> " << p.opt2;
            }
            std::cout << "\n";
        }
    }
    if (opts.stopAfter >= StopAfter::Link) {
        if (worst != kExitOk) {
            const std::string base = outputBase(opts);
            std::cerr << "icc: note: the program was not linked because a file failed to compile\n";
            noteKeptStaleOutput(base + ".linked.asm");
            if (opts.stopAfter == StopAfter::Exe) {
                noteKeptStaleOutput(base + ".obj");
                noteKeptStaleOutput(base + ".exe");
            }
            return worst;
        }
        return runLinkAndBuild(opts);
    }
    return worst;
}
