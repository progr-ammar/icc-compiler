#ifndef ICC_ASM_EMULATOR_H
#define ICC_ASM_EMULATOR_H

// A small interpreter for the 32-bit x86 subset that CodeGen 1 and CodeGen 2 emit,
// used by the tests to show that a .cg2.asm computes exactly what its .cg1.asm
// computes. It executes the records of one or more AsmModules (FUNC_ENTRY labels are
// global, so a call into another module resolves like a linked program), and it
// reports any memory access below esp, any unknown instruction and any
// unbalanced stack as an error. The stack is pre-filled with a 0xCD pattern, so a
// read of a slot that was never written shows up as a wrong result.
//
// Modelled subset and limitations (Phase 7):
//   * registers eax, ebx, ecx, edx, ebp, esp and ax / cx / dx / al / cl; operands
//     are registers, immediates and "dword|word|byte [ebp +/- k]" memory;
//   * EFLAGS are produced only by cmp. Every other instruction that changes flags on
//     real hardware (add, sub, imul, xor, shl, shr, sar, div, idiv, call) marks them
//     invalid, and a setcc / je that reads invalid flags is an error: the program may
//     not depend on flags it did not set with cmp;
//   * callee-saved ebx must be preserved by every call (checked at each return) and
//     by the function under test; esi / edi are not modelled;
//   * call _ExitProcess@4 (Phase 8 _start) ends the run with the pushed exit code;
//   * #DE is modelled for a zero divisor and a quotient overflow; instruction
//     encoding, alignment and timing are not modelled.

#include <cstdint>
#include <exception>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "asm.h"

namespace asmemu {

struct Result {
    bool ok = false;
    std::string error;
    uint32_t eax = 0;
    long steps = 0;
    long memOps = 0;   // [ebp +/- k] operand reads and writes (push / pop not included)
    long calls = 0;    // function invocations, including the one under test
    bool exited = false;   // the program ended through call _ExitProcess@4 (eax = exit code)
};

class Machine {
public:
    explicit Machine(const std::vector<const AsmModule*>& modules) {
        for (std::size_t m = 0; m < modules.size(); ++m) {
            for (const AsmRecord& r : modules[m]->records) {
                if (r.recKind == "DIR") {
                    continue;
                }
                if (r.recKind == "LBL") {
                    if (r.field2 == "FUNC_ENTRY") {
                        entry_[r.field1] = code_.size();
                    } else {
                        branch_[std::make_pair(static_cast<int>(m), r.field1)] = code_.size();
                    }
                }
                code_.push_back(Step{&r, static_cast<int>(m)});
            }
        }
    }

    // Every mnemonic this interpreter executes; anything else stops a run with an
    // "unsupported instruction" error, so coverage gaps are reported, never skipped
    static bool supports(const std::string& op) {
        static const char* const kOps[] = {"push", "pop", "mov", "movsx", "movzx", "add", "sub", "imul", "xor",
                                           "cdq", "cwd", "cwde", "idiv", "div", "cmp", "sete", "setne", "setl",
                                           "setge", "setle", "setg", "setb", "setae", "setbe", "seta", "je",
                                           "jmp", "call", "ret", "shl", "shr", "sar"};
        for (const char* k : kOps) {
            if (op == k) {
                return true;
            }
        }
        return false;
    }

    Result call(const std::string& func, const std::vector<uint32_t>& args, long maxSteps = 2000000) {
        Result res;
        const auto e = entry_.find(func);
        if (e == entry_.end()) {
            res.error = "no function " + func;
            return res;
        }
        mem_.assign(kMemSize, 0xCD);
        esp_ = kStackTop;
        ebp_ = 0xDEAD0000u;
        eax_ = 0x11111111u;
        ecx_ = 0x22222222u;
        edx_ = 0x33333333u;
        ebx_ = kCallerEbx;
        flagsValid_ = false;
        savedEbx_.clear();
        memOps_ = 0;
        res.calls = 1;
        for (std::size_t i = args.size(); i-- > 0;) {
            push(args[i]);
        }
        push(kSentinel);
        std::size_t pc = e->second;
        try {
            while (true) {
                if (++res.steps > maxSteps) {
                    throw std::string("step limit exceeded");
                }
                if (pc >= code_.size()) {
                    throw std::string("fell off the end of the code");
                }
                const AsmRecord& r = *code_[pc].rec;
                const int module = code_[pc].module;
                ++pc;
                if (r.recKind == "LBL") {
                    continue;
                }
                const std::string& op = r.field1;
                const std::string& a = r.field2;
                const std::string& b = r.field3;
                if (op == "push") {
                    push(get(a));
                } else if (op == "pop") {
                    set(a, pop());
                } else if (op == "mov") {
                    set(a, get(b));
                } else if (op == "movsx") {
                    const int bits = width(b);
                    uint32_t v = get(b);
                    if (bits == 16) v = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v)));
                    if (bits == 8) v = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v)));
                    set(a, v);
                } else if (op == "movzx") {
                    set(a, get(b));
                } else if (op == "add") {
                    set(a, get(a) + get(b));
                    flagsValid_ = false;
                } else if (op == "sub") {
                    set(a, get(a) - get(b));
                    flagsValid_ = false;
                } else if (op == "imul") {
                    set(a, static_cast<uint32_t>(static_cast<int64_t>(static_cast<int32_t>(signExt(a, get(a)))) *
                                                 static_cast<int32_t>(signExt(b, get(b)))));
                    flagsValid_ = false;
                } else if (op == "xor") {
                    set(a, get(a) ^ get(b));
                    flagsValid_ = false;
                } else if (op == "shl" || op == "shr" || op == "sar") {
                    shift(op, a, get(b) & 31u);
                    flagsValid_ = false;
                } else if (op == "cdq") {
                    edx_ = (eax_ & 0x80000000u) ? 0xFFFFFFFFu : 0u;
                } else if (op == "cwd") {
                    set("dx", (eax_ & 0x8000u) ? 0xFFFFu : 0u);
                } else if (op == "cwde") {
                    eax_ = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(eax_ & 0xFFFFu)));
                } else if (op == "idiv" || op == "div") {
                    divide(op == "idiv", a);
                    flagsValid_ = false;
                } else if (op == "cmp") {
                    compare(get(a), get(b));
                } else if (op.size() > 3 && op.compare(0, 3, "set") == 0) {
                    requireFlags(r.nasmText);
                    set(a, condition(op.substr(3)) ? 1u : 0u);
                } else if (op == "je" || op == "jmp") {
                    if (op == "je") {
                        requireFlags(r.nasmText);
                    }
                    if (op == "jmp" || zf_) {
                        const auto t = branch_.find(std::make_pair(module, a));
                        if (t == branch_.end()) {
                            throw "jump to unknown label " + a;
                        }
                        pc = t->second;
                    }
                } else if (op == "call") {
                    const auto t = entry_.find(a);
                    if (t == entry_.end() && a == "_ExitProcess@4") {
                        // Win32 ExitProcess (stdcall, never returns): the process ends with
                        // the pushed uExitCode, as the Phase 8 _start stub expects
                        res.ok = true;
                        res.exited = true;
                        res.eax = load(esp_, 4);
                        res.memOps = memOps_;
                        return res;
                    }
                    if (t == entry_.end()) {
                        throw "call to unresolved symbol " + a;
                    }
                    push(kReturnBase + static_cast<uint32_t>(pc));
                    savedEbx_.push_back(ebx_);
                    ++res.calls;
                    flagsValid_ = false;
                    pc = t->second;
                } else if (op == "ret") {
                    const uint32_t ra = pop();
                    flagsValid_ = false;
                    if (ra == kSentinel) {
                        if (esp_ != kStackTop - 4 * static_cast<uint32_t>(args.size())) {
                            throw std::string("unbalanced stack on return");
                        }
                        if (ebx_ != kCallerEbx) {
                            throw std::string("callee-saved ebx not preserved by " + func);
                        }
                        res.ok = true;
                        res.eax = eax_;
                        res.memOps = memOps_;
                        return res;
                    }
                    if (savedEbx_.empty() || savedEbx_.back() != ebx_) {
                        throw std::string("callee-saved ebx not preserved across a call");
                    }
                    savedEbx_.pop_back();
                    pc = ra - kReturnBase;
                } else {
                    throw "unsupported instruction '" + r.nasmText + "'";
                }
            }
        } catch (const std::string& msg) {
            res.error = msg;
        } catch (const std::exception& ex) {
            res.error = std::string("emulator exception: ") + ex.what();
        }
        return res;
    }

private:
    struct Step {
        const AsmRecord* rec;
        int module;
    };
    static constexpr uint32_t kMemSize = 0x10000;
    static constexpr uint32_t kStackTop = 0xFF00;
    static constexpr uint32_t kSentinel = 0xEEEEEEEEu;
    static constexpr uint32_t kReturnBase = 0x70000000u;
    static constexpr uint32_t kCallerEbx = 0x44444444u;

    std::vector<Step> code_;
    std::map<std::string, std::size_t> entry_;
    std::map<std::pair<int, std::string>, std::size_t> branch_;
    std::vector<uint8_t> mem_;
    uint32_t eax_ = 0, ebx_ = 0, ecx_ = 0, edx_ = 0, ebp_ = 0, esp_ = 0;
    bool zf_ = false, sf_ = false, cf_ = false, of_ = false;
    bool flagsValid_ = false;
    mutable long memOps_ = 0;
    std::vector<uint32_t> savedEbx_;   // ebx at every active call, checked at its return

    void requireFlags(const std::string& text) const {
        if (!flagsValid_) {
            throw "'" + text + "' reads EFLAGS that no cmp produced (invalidated)";
        }
    }

    void shift(const std::string& op, const std::string& dst, uint32_t count) {
        const int w = width(dst);
        uint32_t v = get(dst);
        if (op == "shl") {
            v = v << count;
        } else if (op == "shr") {
            v = v >> count;
        } else if (w == 16) {
            v = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v)) >> count);
        } else {
            v = static_cast<uint32_t>(static_cast<int32_t>(v) >> count);
        }
        set(dst, w == 16 ? (v & 0xFFFFu) : v);
    }

    static int width(const std::string& op) {
        if (op.compare(0, 6, "dword ") == 0) return 32;
        if (op.compare(0, 5, "word ") == 0) return 16;
        if (op.compare(0, 5, "byte ") == 0) return 8;
        if (op == "ax" || op == "cx" || op == "dx") return 16;
        if (op == "al" || op == "cl") return 8;
        return 32;
    }

    static uint32_t signExt(const std::string& op, uint32_t v) {
        const int w = width(op);
        if (w == 16) return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v)));
        if (w == 8) return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v)));
        return v;
    }

    uint32_t address(const std::string& op) const {
        const std::size_t b = op.find("[ebp ");
        const std::size_t e = op.find(']', b);
        if (b == std::string::npos || e == std::string::npos) {
            throw "bad memory operand '" + op + "'";
        }
        const long off = std::stol(op.substr(b + 7, e - b - 7));
        return op[b + 5] == '-' ? ebp_ - static_cast<uint32_t>(off) : ebp_ + static_cast<uint32_t>(off);
    }

    void checkAccess(uint32_t addr, int bytes) const {
        if (addr < esp_) {
            throw std::string("memory access below esp");
        }
        if (addr + static_cast<uint32_t>(bytes) > kMemSize) {
            throw std::string("memory access outside the stack");
        }
    }

    uint32_t load(uint32_t addr, int bytes) const {
        checkAccess(addr, bytes);
        uint32_t v = 0;
        for (int i = bytes - 1; i >= 0; --i) {
            v = (v << 8) | mem_[addr + static_cast<uint32_t>(i)];
        }
        return v;
    }

    void storeMem(uint32_t addr, int bytes, uint32_t v) {
        checkAccess(addr, bytes);
        for (int i = 0; i < bytes; ++i) {
            mem_[addr + static_cast<uint32_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
        }
    }

    uint32_t get(const std::string& op) const {
        if (op == "eax") return eax_;
        if (op == "ebx") return ebx_;
        if (op == "ecx") return ecx_;
        if (op == "edx") return edx_;
        if (op == "ebp") return ebp_;
        if (op == "esp") return esp_;
        if (op == "ax") return eax_ & 0xFFFFu;
        if (op == "cx") return ecx_ & 0xFFFFu;
        if (op == "dx") return edx_ & 0xFFFFu;
        if (op == "al") return eax_ & 0xFFu;
        if (op == "cl") return ecx_ & 0xFFu;
        if (op.find('[') != std::string::npos) {
            ++memOps_;
            return load(address(op), width(op) / 8);
        }
        return static_cast<uint32_t>(std::stoll(op));
    }

    void set(const std::string& op, uint32_t v) {
        if (op == "eax") eax_ = v;
        else if (op == "ebx") ebx_ = v;
        else if (op == "ecx") ecx_ = v;
        else if (op == "edx") edx_ = v;
        else if (op == "ebp") ebp_ = v;
        else if (op == "esp") esp_ = v;
        else if (op == "ax") eax_ = (eax_ & 0xFFFF0000u) | (v & 0xFFFFu);
        else if (op == "cx") ecx_ = (ecx_ & 0xFFFF0000u) | (v & 0xFFFFu);
        else if (op == "dx") edx_ = (edx_ & 0xFFFF0000u) | (v & 0xFFFFu);
        else if (op == "al") eax_ = (eax_ & 0xFFFFFF00u) | (v & 0xFFu);
        else if (op.find('[') != std::string::npos) {
            ++memOps_;
            storeMem(address(op), width(op) / 8, v);
        }
        else throw "cannot write operand '" + op + "'";
    }

    void push(uint32_t v) {
        esp_ -= 4;
        storeMem(esp_, 4, v);
    }

    uint32_t pop() {
        const uint32_t v = load(esp_, 4);
        esp_ += 4;
        return v;
    }

    void compare(uint32_t a, uint32_t b) {
        const uint32_t r = a - b;
        flagsValid_ = true;
        zf_ = (r == 0);
        sf_ = (r >> 31) != 0;
        cf_ = a < b;
        of_ = (((a ^ b) & (a ^ r)) >> 31) != 0;
    }

    bool condition(const std::string& cc) const {
        if (cc == "e") return zf_;
        if (cc == "ne") return !zf_;
        if (cc == "l") return sf_ != of_;
        if (cc == "ge") return sf_ == of_;
        if (cc == "le") return zf_ || sf_ != of_;
        if (cc == "g") return !zf_ && sf_ == of_;
        if (cc == "b") return cf_;
        if (cc == "ae") return !cf_;
        if (cc == "be") return cf_ || zf_;
        if (cc == "a") return !cf_ && !zf_;
        throw "unsupported condition set" + cc;
    }

    void divide(bool isSigned, const std::string& divisorReg) {
        if (divisorReg == "ecx") {
            if (ecx_ == 0) throw std::string("#DE: division by zero");
            if (isSigned) {
                const int64_t n = static_cast<int64_t>((static_cast<uint64_t>(edx_) << 32) | eax_);
                const int64_t d = static_cast<int32_t>(ecx_);
                const int64_t q = n / d;
                if (q > 2147483647LL || q < -2147483648LL) throw std::string("#DE: quotient overflow");
                eax_ = static_cast<uint32_t>(q);
                edx_ = static_cast<uint32_t>(n % d);
            } else {
                const uint64_t n = (static_cast<uint64_t>(edx_) << 32) | eax_;
                const uint64_t q = n / ecx_;
                if (q > 0xFFFFFFFFull) throw std::string("#DE: quotient overflow");
                eax_ = static_cast<uint32_t>(q);
                edx_ = static_cast<uint32_t>(n % ecx_);
            }
        } else if (divisorReg == "cx") {
            const uint32_t d16 = ecx_ & 0xFFFFu;
            if (d16 == 0) throw std::string("#DE: division by zero");
            const uint32_t n32 = ((edx_ & 0xFFFFu) << 16) | (eax_ & 0xFFFFu);
            uint32_t q = 0;
            uint32_t rem = 0;
            if (isSigned) {
                const int32_t n = static_cast<int32_t>(n32);
                const int32_t d = static_cast<int16_t>(d16);
                const int32_t sq = n / d;
                if (sq > 32767 || sq < -32768) throw std::string("#DE: quotient overflow");
                q = static_cast<uint32_t>(sq);
                rem = static_cast<uint32_t>(n % d);
            } else {
                q = n32 / d16;
                if (q > 0xFFFFu) throw std::string("#DE: quotient overflow");
                rem = n32 % d16;
            }
            set("ax", q);
            set("dx", rem);
        } else {
            throw "unsupported divisor " + divisorReg;
        }
    }
};

} // namespace asmemu

#endif // ICC_ASM_EMULATOR_H
