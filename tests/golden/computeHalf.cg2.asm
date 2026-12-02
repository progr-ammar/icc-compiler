; @FORMAT | ICC_CG2_ASM | v1.0
; @SOURCE | computeHalf.citu
; @TOTAL_RECORDS | 15
; @MEM_FUNC | computeHalf | 4
; @MEM_SYM | 0 | base | computeHalf | 4 | +8
; @MEM_SYM | 1 | res | computeHalf | 4 | -4
section .text                  ; @DIR | 0 | SECTION | .text | code section
global computeHalf             ; @DIR | 1 | GLOBAL | computeHalf | export symbol
computeHalf:                   ; @LBL | 2 | computeHalf | FUNC_ENTRY | computeHalf | 1 | entry label
push ebp                       ; @INS | 3 | push | ebp | @NONE | @NONE | 1 | save ebp
mov ebp, esp                   ; @INS | 4 | mov | ebp | esp | @NONE | 1 | set frame pointer
sub esp, 4                     ; @INS | 5 | sub | esp | 4 | @NONE | 1 | allocate res
mov eax, dword [ebp + 8]       ; @INS | 6 | mov | eax | dword [ebp + 8] | uint32 | 9 | load base
mov ecx, 2                     ; @INS | 7 | mov | ecx | 2 | uint32 | 9 | load divisor 2
xor edx, edx                   ; @INS | 8 | xor | edx | edx | uint32 | 9 | zero upper 32 bits
div ecx                        ; @INS | 9 | div | ecx | @NONE | uint32 | 9 | unsigned divide edx:eax by ecx
mov dword [ebp - 4], eax       ; @INS | 10 | mov | dword [ebp - 4] | eax | uint32 | 7 | store quotient into res
mov eax, dword [ebp - 4]       ; @INS | 11 | mov | eax | dword [ebp - 4] | uint32 | 12 | load return value res
mov esp, ebp                   ; @INS | 12 | mov | esp | ebp | @NONE | 12 | restore esp
pop ebp                        ; @INS | 13 | pop | ebp | @NONE | @NONE | 12 | restore ebp
ret                            ; @INS | 14 | ret | @NONE | @NONE | uint32 | 12 | return to caller
; @END_FILE
